//! Navigator: local files, plus web URLs and sockets through net.rs. Paths are WASI paths: "/" is the host's root folder (sd: on Wii U).

use crate::host;
use async_channel::{Receiver, Sender};
use indexmap::IndexMap;
use ruffle_core::backend::navigator::{
    ErrorResponse, NavigationMethod, NavigatorBackend, NullSpawner, OwnedFuture, Request,
    SuccessResponse, fetch_path, resolve_url_with_relative_base_path,
};
use ruffle_core::loader::Error;
use ruffle_core::socket::{SocketAction, SocketHandle};
use std::cell::RefCell;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::Duration;
use url::{ParseError, Url};

pub struct HostNavigator {
    spawner: NullSpawner,
    /// The movie's folder: relative URLs ("levels.xml") load from next to the SWF, like desktop Ruffle.
    base_path: PathBuf,
    /// A game's own folder (swf/<folder>), which stands in for the top of its website.
    site_root: Option<PathBuf>,
    /// What the pack has loaded, if the movie is a Jackbox party pack (rw_tick looks at it too).
    pub pack: Rc<RefCell<Pack>>,
}

/// A Jackbox party pack loads its menu (games/Picker/Picker.swf), then the game that's picked, then its menu again...
#[derive(Default)]
pub struct Pack {
    /// The game (its folder in games/) whose SWF was loaded last.
    game: Option<String>,
    /// It has asked for its menu.
    pub at_menu: bool,
    /// It has loaded a game since.
    played: bool,
    /// It has asked for its menu again after a game. Every game a pack has loaded stays in memory (its classes live
    /// in the pack's own domain), which only has room for two or three: so the pack is started again instead, and
    /// this request is never answered.
    pub menu_again: bool,
}

impl Pack {
    /// An SWF in the pack's games/ folder is asked for: "Quiplash3/Quiplash3.swf".
    fn loads(&mut self, swf: &str) {
        let Some((game, _)) = swf.split_once('/') else { return };
        if swf.eq_ignore_ascii_case("Picker/Picker.swf") {
            self.menu_again = self.played;
            self.at_menu = true;
        } else if self.at_menu && !game.eq_ignore_ascii_case("Picker") {
            self.played = true;
        }
        self.game = Some(game.to_owned());
    }
}

impl HostNavigator {
    pub fn new(spawner: NullSpawner, movie_url: &str) -> Self {
        let base_path = movie_folder(movie_url);
        let site_root = site_root(&base_path);
        Self { spawner, base_path, site_root, pack: Rc::default() }
    }

    /// Where a game saved with its website finds a file the browser would have found: "/flash/a.pak" and
    /// "http://its.site/flash/a.pak" start at the site's top, and relative links at the page, not the SWF.
    fn on_site(&self, url: &str) -> Option<String> {
        let parsed = self.resolve_url(url).ok()?;
        // Games wait for these online files before they start (a portal's API, an ad): the app carries
        // stand-ins, whose services do nothing. (content/stubs; Mochi is blocked by the engine itself, and
        // games handle that.)
        const STAND_INS: &[(&str, &str, &str)] = &[
            ("agi.armorgames.com", "/AGI.swf", "AGI.swf"),
            ("kongregate.com", "/API_AS3_Local.swf", "Kongregate.swf"),
            ("cpmstar.com", "/adviewas3.swf", "Blank.swf"),
            ("cpmstar.com", "/adviewas2.swf", "BlankAS2.swf"),
            ("gunblood.com", ".swf", "BlankAS2.swf"),
        ];
        if let Some(host) = parsed.host_str() {
            for (site, ending, file) in STAND_INS {
                if (host == *site || host.ends_with(&format!(".{site}"))) && parsed.path().ends_with(ending) {
                    host::log(2, &format!("online file {parsed} replaced by the app's stand-in {file}"));
                    return Some(format!("file:///.content/stubs/{file}"));
                }
            }
        }
        let root = self.site_root.as_ref()?;
        let path = percent_decode(parsed.path());
        let relative = match parsed.scheme() {
            "file" => {
                if is_file(Path::new(&path)) {
                    if let Some(swf) = pack_swf(root, &path) {
                        self.pack.borrow_mut().loads(swf);
                    }
                    return None;
                }
                path.strip_prefix(self.base_path.to_str()?).unwrap_or(&path)
            }
            "http" | "https" => &path,
            _ => return None,
        };
        let relative = relative.trim_start_matches('/');
        let mut local = root.join(relative);
        if !is_file(&local) {
            if parsed.scheme() != "file" {
                return None;
            }
            local = in_pack_game(root, self.pack.borrow().game.as_deref()?, relative)?;
            host::log(2, &format!("{relative} isn't in the pack's folder: using {}", local.display()));
        }
        let mut found = Url::parse("file:///").ok()?;
        found.set_path(local.to_str()?);
        Some(found.into())
    }
}

fn is_file(path: &Path) -> bool {
    std::fs::metadata(path).is_ok_and(|m| m.is_file())
}

/// ".../swf/Pack/games/Quiplash3/Quiplash3.swf" -> "Quiplash3/Quiplash3.swf"; none for other files.
fn pack_swf<'a>(root: &Path, path: &'a str) -> Option<&'a str> {
    if !path.to_ascii_lowercase().ends_with(".swf") {
        return None;
    }
    path.strip_prefix(root.to_str()?)?.strip_prefix("/games/")
}

/// Jackbox games have some addresses written in as if they weren't in a pack: Party Pack 7's Quiplash 3 asks for
/// "swf/quiplash3_global.swf", which is games/Quiplash3/swf/quiplash3_global.swf. `game` is the one being played.
/// (No looking through games/ for it: the host has no directory listing.)
fn in_pack_game(root: &Path, game: &str, relative: &str) -> Option<PathBuf> {
    let local = root.join("games").join(game).join(relative);
    is_file(&local).then_some(local)
}

/// "/wiiu/apps/x/swf/game/flash" -> "/wiiu/apps/x/swf/game"; none for an SWF directly in swf/.
fn site_root(movie_folder: &Path) -> Option<PathBuf> {
    let folder = movie_folder.to_str()?;
    let after = folder.find("/swf/")? + "/swf/".len();
    let end = folder[after..].find('/').map_or(folder.len(), |at| after + at);
    Some(PathBuf::from(&folder[..end]))
}

/// "file:///wiiu/apps/x/swf/en/game.swf" -> "/wiiu/apps/x/swf/en" (percent-decoded); "/" if it isn't a file URL.
fn movie_folder(movie_url: &str) -> PathBuf {
    let Some(path) = movie_url.strip_prefix("file://") else {
        return PathBuf::from("/");
    };
    let path = path.split(['?', '#']).next().unwrap_or("");
    let Some(slash) = path.rfind('/') else {
        return PathBuf::from("/");
    };
    PathBuf::from(percent_decode(&path[..slash.max(1)]))
}

pub fn percent_decode(text: &str) -> String {
    let bytes = text.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        let hex = |b: u8| (b as char).to_digit(16);
        if bytes[i] == b'%' && i + 2 < bytes.len() {
            if let (Some(h), Some(l)) = (hex(bytes[i + 1]), hex(bytes[i + 2])) {
                out.push((h * 16 + l) as u8);
                i += 3;
                continue;
            }
        }
        out.push(bytes[i]);
        i += 1;
    }
    String::from_utf8_lossy(&out).into_owned()
}

impl NavigatorBackend for HostNavigator {
    fn navigate_to_url(
        &self,
        url: &str,
        _target: &str,
        _vars_method: Option<(NavigationMethod, IndexMap<String, String>)>,
    ) {
        host::log(2, &format!("navigate_to_url ignored: {url}"));
    }

    fn fetch(&self, request: Request) -> OwnedFuture<Box<dyn SuccessResponse>, ErrorResponse> {
        let on_site = self.on_site(request.url());
        if self.pack.borrow().menu_again {
            return Box::pin(std::future::pending());
        }
        if on_site.is_none() && crate::net::is_web_url(request.url()) {
            return Box::pin(crate::net::fetch(request));
        }
        fetch_path(self, "HostNavigator", on_site.as_deref().unwrap_or(request.url()), None)
    }

    fn resolve_url(&self, url: &str) -> Result<Url, ParseError> {
        resolve_url_with_relative_base_path(self, self.base_path.clone(), url)
    }

    fn spawn_future(&mut self, future: OwnedFuture<(), Error>) {
        self.spawner.spawn_local(future);
    }

    fn pre_process_url(&self, url: Url) -> Url {
        url
    }

    fn connect_socket(
        &mut self,
        host: String,
        port: u16,
        timeout: Duration,
        handle: SocketHandle,
        receiver: Receiver<Vec<u8>>,
        sender: Sender<SocketAction>,
    ) {
        host::log(2, &format!("net: game opens a socket to {host}:{port}"));
        self.spawner.spawn_local(Box::pin(crate::net::run_socket(host, port, timeout, handle, receiver, sender)));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pack_games_files() {
        let root = std::env::temp_dir().join(format!("pack-{}", std::process::id()));
        let put = |file: &str| {
            let path = root.join(file);
            std::fs::create_dir_all(path.parent().unwrap()).unwrap();
            std::fs::write(path, "x").unwrap();
        };
        put("games/Quiplash3/swf/quiplash3_global.swf");
        put("games/Quiplash3/data/start.swf");
        put("games/JackboxTalks/data/start.swf");
        let game = |file: &str| root.join("games").join(file);

        let global = "swf/quiplash3_global.swf";
        assert_eq!(in_pack_game(&root, "Quiplash3", global), Some(game("Quiplash3/swf/quiplash3_global.swf")));
        assert_eq!(in_pack_game(&root, "JackboxTalks", global), None);
        assert_eq!(in_pack_game(&root, "JackboxTalks", "data/start.swf"), Some(game("JackboxTalks/data/start.swf")));
        assert_eq!(in_pack_game(&root, "Quiplash3", "swf"), None);
        assert_eq!(in_pack_game(&root, "Quiplash3", ""), None);

        let main = game("Quiplash3/Quiplash3.swf");
        assert_eq!(pack_swf(&root, main.to_str().unwrap()), Some("Quiplash3/Quiplash3.swf"));
        assert_eq!(pack_swf(&root, root.join("TJPPLoader.swf").to_str().unwrap()), None);
        assert_eq!(pack_swf(&root, game("Quiplash3/content/Prompts.jet").to_str().unwrap()), None);
        std::fs::remove_dir_all(&root).unwrap();
    }

    /// Whether the pack is to be started again after each of these SWFs in games/ was asked for.
    fn restarts(swfs: &[&str]) -> Vec<bool> {
        let mut pack = Pack::default();
        swfs.iter()
            .map(|swf| {
                pack.loads(swf);
                pack.menu_again
            })
            .collect()
    }

    #[test]
    fn pack_menu_after_a_game() {
        const MENU: &str = "Picker/Picker.swf";
        // The menu the first time, a game with its own SWFs, and the menu again.
        assert_eq!(restarts(&[MENU, "Quiplash3/Quiplash3.swf", "Quiplash3/swf/quiplash3_lobby.swf", MENU]), [false, false, false, true]);
        assert_eq!(restarts(&["picker/picker.swf", "quiplash3/Quiplash3.swf", "Picker/picker.swf"]), [false, false, true]);
        // Menu, start screen, menu: no game was played. Nor does what the menu loads for itself count as one.
        assert_eq!(restarts(&[MENU, MENU]), [false, false]);
        assert_eq!(restarts(&[MENU, "Picker/swf/settings.swf", MENU]), [false, false, false]);
        // What a pack loads on its way to its menu isn't a game either (it would be started again forever).
        assert_eq!(restarts(&["Shared/shared.swf", MENU]), [false, false]);
        // No menu, no restart.
        assert_eq!(restarts(&["Quiplash3/Quiplash3.swf", "Quiplash3/Quiplash3.swf", "menu.swf"]), [false, false, false]);
    }
}

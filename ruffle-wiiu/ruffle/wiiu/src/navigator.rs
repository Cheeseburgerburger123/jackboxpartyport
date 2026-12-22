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
use std::time::Duration;
use url::{ParseError, Url};

pub struct HostNavigator {
    spawner: NullSpawner,
    /// The movie's folder: relative URLs ("levels.xml") load from next to the SWF, like desktop Ruffle.
    base_path: PathBuf,
    /// A game's own folder (swf/<folder>), which stands in for the top of its website.
    site_root: Option<PathBuf>,
    /// The Jackbox pack game (its folder in games/) whose SWF was loaded last.
    pack_game: RefCell<Option<String>>,
}

impl HostNavigator {
    pub fn new(spawner: NullSpawner, movie_url: &str) -> Self {
        let base_path = movie_folder(movie_url);
        let site_root = site_root(&base_path);
        Self { spawner, base_path, site_root, pack_game: RefCell::new(None) }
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
                    if let Some(game) = pack_game_of(root, &path) {
                        *self.pack_game.borrow_mut() = Some(game);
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
            local = in_pack_game(root, relative, self.pack_game.borrow().as_deref())?;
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

/// ".../swf/Pack/games/Quiplash3/Quiplash3.swf" -> "Quiplash3"; none for other files.
fn pack_game_of(root: &Path, path: &str) -> Option<String> {
    if !path.to_ascii_lowercase().ends_with(".swf") {
        return None;
    }
    let rest = path.strip_prefix(root.to_str()?)?.strip_prefix("/games/")?;
    Some(rest.split_once('/')?.0.to_owned())
}

/// Some Jackbox packs' games (Party Pack 7's) ask for their own files as if they were in the pack's folder:
/// "swf/quiplash3_global.swf" for games/Quiplash3/swf/quiplash3_global.swf. Looks in the game that was loaded
/// last, then in every game, where it only counts if a single one has it.
fn in_pack_game(root: &Path, relative: &str, current: Option<&str>) -> Option<PathBuf> {
    if relative.is_empty() || relative.split('/').any(|part| part == "..") {
        return None;
    }
    let games = root.join("games");
    if let Some(found) = current.map(|game| games.join(game).join(relative)).filter(|f| is_file(f)) {
        return Some(found);
    }
    let mut found = std::fs::read_dir(&games).ok()?.flatten().map(|e| e.path().join(relative)).filter(|f| is_file(f));
    let only = found.next()?;
    found.next().is_none().then_some(only)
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
        assert_eq!(in_pack_game(&root, global, None), Some(game("Quiplash3/swf/quiplash3_global.swf")));
        // Two games have it: only the one being played counts.
        assert_eq!(in_pack_game(&root, "data/start.swf", None), None);
        assert_eq!(in_pack_game(&root, "data/start.swf", Some("JackboxTalks")), Some(game("JackboxTalks/data/start.swf")));
        assert_eq!(in_pack_game(&root, "swf/missing.swf", Some("Quiplash3")), None);
        assert_eq!(in_pack_game(&root, "../x", Some("Quiplash3")), None);

        let main = game("Quiplash3/Quiplash3.swf");
        assert_eq!(pack_game_of(&root, main.to_str().unwrap()).as_deref(), Some("Quiplash3"));
        assert_eq!(pack_game_of(&root, root.join("TJPPLoader.swf").to_str().unwrap()), None);
        std::fs::remove_dir_all(&root).unwrap();
    }
}

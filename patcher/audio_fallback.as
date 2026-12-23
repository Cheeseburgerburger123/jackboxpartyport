// Plays the game's sounds from MP3s (fmod/fmod-index.json) when there is no FMOD: added to AudioEvent by the patcher.
      private static const FALLBACK_INDEX_URL:String = "fmod/fmod-index.json";
      private static const FALLBACK_PREFIXES:Array = ["bsfx","q3","tmp2","teeko","loader","picker"];
      private static var _fallbackIndex:Object = null;
      private static var _fallbackIndexState:int = 0;
      private static var _fallbackIndexWaiting:Array = [];
      private var _fallbackSound:Sound = null;
      private var _fallbackChannel:SoundChannel = null;
      private var _fallbackLoop:Boolean = false;
      private var _fallbackLoopStart:Number = 0;
      private var _fallbackBaseVolume:Number = 1;
      private var _fallbackVolume:Number = 1;
      private var _fallbackPausedAt:Number = -1;

      private static function _withFallbackIndex(doneFn:Function) : void
      {
         var loader:flash.net.URLLoader = null;
         var finish:Function = null;
         if(_fallbackIndexState == 2)
         {
            doneFn();
            return;
         }
         _fallbackIndexWaiting.push(doneFn);
         if(_fallbackIndexState == 1)
         {
            return;
         }
         _fallbackIndexState = 1;
         finish = function(index:Object):void
         {
            var waiting:Array = _fallbackIndexWaiting;
            var i:int = 0;
            _fallbackIndex = index;
            _fallbackIndexState = 2;
            _fallbackIndexWaiting = [];
            i = 0;
            while(i < waiting.length)
            {
               waiting[i]();
               i++;
            }
         };
         loader = new flash.net.URLLoader();
         loader.addEventListener(Event.COMPLETE,function(evt:Event):void
         {
            var index:Object = jackboxgames.nativeoverride.JSON.deserialize(String(loader.data));
            if(index == null)
            {
               Logger.warning("AudioEvent fallback: could not parse " + FALLBACK_INDEX_URL);
            }
            finish(index);
         });
         loader.addEventListener(IOErrorEvent.IO_ERROR,function(evt:Event):void
         {
            Logger.warning("AudioEvent fallback: could not load " + FALLBACK_INDEX_URL);
            finish(null);
         });
         loader.load(new flash.net.URLRequest(FALLBACK_INDEX_URL));
      }

      private static function _normalize(s:String) : String
      {
         var stripped:Boolean = true;
         var i:int = 0;
         var p:String = null;
         s = s.toLowerCase().replace(/[^a-z0-9]/g,"");
         while(stripped)
         {
            stripped = false;
            i = 0;
            while(i < FALLBACK_PREFIXES.length)
            {
               p = FALLBACK_PREFIXES[i];
               if(s.indexOf(p) == 0 && s.length > p.length)
               {
                  s = s.substr(p.length);
                  stripped = true;
               }
               i++;
            }
         }
         s = s.replace(/\d*lufs$/,"");
         s = s.replace(/pp7$/,"");
         return s.replace(/mix\d*$/,"");
      }

      private static function _currentGame() : String
      {
         var parts:Array = JBGLoader.instance.getMediaUrl("").split("/");
         return parts.length >= 2 ? String(parts[1]).toLowerCase() : "";
      }

      private static function _bankRank(file:String, banks:Array) : int
      {
         var parts:Array = file.split("/");
         var bank:String = parts.length >= 2 ? String(parts[1]) : "";
         var i:int = 0;
         i = 0;
         while(i < banks.length)
         {
            if(bank.indexOf(banks[i]) == 0)
            {
               return i;
            }
            i++;
         }
         return banks.length;
      }

      // Whether the file belongs to a game (or the menu) other than the one whose banks these are.
      private static function _isAnothers(file:String, banks:Array) : Boolean
      {
         var gameBanks:Object = _fallbackIndex.gameBanks;
         var g:String = null;
         var theirs:Array = null;
         if(gameBanks == null || _bankRank(file,banks) < banks.length)
         {
            return false;
         }
         for(g in gameBanks)
         {
            theirs = gameBanks[g] as Array;
            if(theirs != null && _bankRank(file,theirs) < theirs.length)
            {
               return true;
            }
         }
         return false;
      }

      private static function _findFallback(eventName:String) : Object
      {
         var name:String = eventName;
         var game:String = _currentGame();
         var overrides:Object = null;
         var keys:Object = null;
         var volumes:Object = null;
         var gameBanks:Object = null;
         var banks:Array = null;
         var parts:Array = null;
         var key:String = null;
         var k:String = null;
         var files:Array = null;
         var exact:Boolean = false;
         var score:Number = Number(NaN);
         var bestFile:String = null;
         var bestScore:Number = Number.MAX_VALUE;
         var i:int = 0;
         var entry:Object = null;
         var isMusic:Boolean = false;
         var ownOnly:Boolean = false;
         if(_fallbackIndex == null || name == null)
         {
            return null;
         }
         if(name.indexOf("event:/") == 0)
         {
            name = name.substr(7);
         }
         volumes = _fallbackIndex.volumes != null ? _fallbackIndex.volumes : {};
         overrides = _fallbackIndex.overrides;
         if(overrides != null)
         {
            entry = overrides[game + "|" + name] != null ? overrides[game + "|" + name] : overrides[name];
            if(entry != null)
            {
               return {
                  "file":entry.file,
                  "loop":Boolean(entry.loop),
                  "volume":(Boolean(entry.music) ? volumes.music : volumes.sfx)
               };
            }
         }
         if(_fallbackIndex.events != null)
         {
            entry = _fallbackIndex.events[game + "|" + name.toLowerCase()];
            if(entry == null)
            {
               entry = _fallbackIndex.events[name.toLowerCase()];
            }
            isMusic = name.toUpperCase().indexOf("MUSIC") >= 0;
            if(entry != null && !(entry is Array) && entry.file != null)
            {
               return {
                  "file":String(entry.file),
                  "loop":Boolean(entry.loop),
                  "loopStart":(isNaN(Number(entry.loopStart)) ? 0 : Number(entry.loopStart)),
                  "volume":(isMusic ? volumes.music : volumes.sfx)
               };
            }
            files = entry as Array;
            if(files != null && files.length > 0)
            {
               bestFile = String(files[int(Math.random() * files.length)]);
               isMusic = name.toUpperCase().indexOf("MUSIC") >= 0;
               return {
                  "file":bestFile,
                  "loop":isMusic && bestFile.toLowerCase().indexOf("loop") >= 0,
                  "volume":(isMusic ? volumes.music : volumes.sfx)
               };
            }
         }
         keys = _fallbackIndex.keys;
         if(keys == null)
         {
            return null;
         }
         parts = name.split("/");
         key = _normalize(parts[parts.length - 1]);
         if(key.length == 0)
         {
            return null;
         }
         // Music and narrators are each game's own: silence is better than another game's. (Effects can be
         // shared: a game's settings menu uses the main menu's.)
         parts = name.toUpperCase().split("/");
         ownOnly = parts.indexOf("MUSIC") >= 0 || parts.indexOf("HOST") >= 0;
         if(name.indexOf("LOADER/") == 0)
         {
            banks = ["Loader_"];
         }
         else if(name.indexOf("PICKER/") == 0)
         {
            banks = ["Picker_"];
         }
         else
         {
            gameBanks = _fallbackIndex.gameBanks;
            banks = gameBanks != null && gameBanks[game] != null ? (gameBanks[game] as Array).concat() : [];
         }
         banks.push("PAUSE");
         for(k in keys)
         {
            exact = k == key;
            if(!(!exact && (key.length < 4 || k.indexOf(key) < 0)))
            {
               files = keys[k];
               i = 0;
               while(i < files.length)
               {
                  score = _bankRank(files[i],banks) * 100000 + (exact ? 0 : 1000 + k.length);
                  if(score < bestScore && !(ownOnly && _isAnothers(files[i],banks)))
                  {
                     bestScore = score;
                     bestFile = files[i];
                  }
                  i++;
               }
            }
         }
         if(bestFile == null)
         {
            return null;
         }
         isMusic = name.toUpperCase().indexOf("MUSIC") >= 0;
         return {
            "file":bestFile,
            "loop":isMusic && bestFile.toLowerCase().indexOf("loop") >= 0,
            "volume":(isMusic ? volumes.music : volumes.sfx)
         };
      }

      private function _fallbackLoad(loadComplete:Function) : void
      {
         var self:AudioEvent = this;
         _withFallbackIndex(function():void
         {
            var entry:Object = null;
            var sound:Sound = null;
            if(self._name == null)
            {
               loadComplete(false);
               return;
            }
            entry = _findFallback(self._name);
            if(entry == null || entry.file == null)
            {
               Logger.info("AudioEvent fallback: no sound for " + self._name);
               loadComplete(false);
               return;
            }
            Logger.info("AudioEvent fallback: " + self._name + " -> " + entry.file);
            self._fallbackLoop = Boolean(entry.loop);
            self._fallbackLoopStart = isNaN(Number(entry.loopStart)) ? 0 : Number(entry.loopStart);
            self._fallbackBaseVolume = isNaN(Number(entry.volume)) ? 1 : Number(entry.volume);
            sound = new Sound();
            sound.addEventListener(Event.COMPLETE,function(evt:Event):void
            {
               if(self._fallbackSound == sound)
               {
                  loadComplete(true);
               }
            });
            sound.addEventListener(IOErrorEvent.IO_ERROR,function(evt:Event):void
            {
               Logger.warning("AudioEvent fallback: could not load " + entry.file);
               if(self._fallbackSound == sound)
               {
                  self._fallbackSound = null;
               }
               loadComplete(false);
            });
            self._fallbackSound = sound;
            sound.load(new flash.net.URLRequest(entry.file));
         });
      }

      private function _fallbackStart(position:Number) : void
      {
         var self:AudioEvent = this;
         var channel:SoundChannel = null;
         this._fallbackStopChannel();
         this._fallbackPausedAt = -1;
         // Play once from `position`; a looping sound then repeats from its loop start (Sound.play's loops
         // always restart from the position given, so that can't be done in one call).
         channel = this._fallbackSound.play(position,0,new SoundTransform(this._fallbackBaseVolume * this._fallbackVolume));
         if(channel == null)
         {
            this.onPlaybackDone(false);
            return;
         }
         this._fallbackChannel = channel;
         channel.addEventListener(Event.SOUND_COMPLETE,function(evt:Event):void
         {
            if(self._fallbackChannel != channel)
            {
               return;
            }
            self._fallbackChannel = null;
            if(self._fallbackLoop)
            {
               self._fallbackRepeat();
               return;
            }
            self.onPlaybackDone(false);
         });
      }

      private function _fallbackRepeat() : void
      {
         var self:AudioEvent = this;
         var channel:SoundChannel = null;
         if(this._fallbackSound == null)
         {
            return;
         }
         channel = this._fallbackSound.play(this._fallbackLoopStart,9999,new SoundTransform(this._fallbackBaseVolume * this._fallbackVolume));
         if(channel == null)
         {
            this.onPlaybackDone(false);
            return;
         }
         this._fallbackChannel = channel;
         channel.addEventListener(Event.SOUND_COMPLETE,function(evt:Event):void
         {
            if(self._fallbackChannel != channel)
            {
               return;
            }
            self._fallbackChannel = null;
            self.onPlaybackDone(false);
         });
      }

      private function _fallbackStopChannel() : void
      {
         if(this._fallbackChannel != null)
         {
            this._fallbackChannel.stop();
            this._fallbackChannel = null;
         }
      }

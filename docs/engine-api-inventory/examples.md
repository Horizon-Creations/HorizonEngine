# Examples in the new API (Thema 360)

These examples show what game code looks like after the rework. They follow the inventory and the owner's decisions:

- Events live in the module they come from.
- Python (and Lua) spell paths exactly like C++.
- Handles have member functions.
- Enums replace strings.

Names that are proposals and not yet decided are marked **(proposal)**.

## The same call in every language

| Language | Call |
|---|---|
| C++ | `Engine::Rendering::DLSS::Upscaling::setMode(Engine::Rendering::DLSS::DLSSUpscalingMode::Quality);` |
| Python | `Engine.Rendering.DLSS.Upscaling.setMode(Engine.Rendering.DLSS.DLSSUpscalingMode.Quality)` |
| Lua | `Engine.Rendering.DLSS.Upscaling.setMode(Engine.Rendering.DLSS.DLSSUpscalingMode.Quality)` |
| HorizonCode | Node "Set Mode", with a green RND stripe and the tooltip "Rendering › DLSS › Upscaling". The mode pin is a dropdown of DLSSUpscalingMode. |

The script root is `Engine`, as in C++: `import Engine` in Python, and a global `Engine` table in Lua **(proposal: the root name)**.

## 1. Game Instance

The Game Instance lives for the whole game, across levels. It keeps the score and the high score, applies the recommended graphics on first start, and counts players.

### C++ (native GameLogic, linked against the engine)

```cpp
#include <Engine/Engine.h>

using namespace Engine;

class MyGameInstance : public Scripting::GameInstance          // (proposal: native class base)
{
public:
    int  score = 0;
    int  highScore = 0;
    int  players = 0;

    void onBeginPlay() override
    {
        // The player settings are already loaded by the engine.
        if (!Storage::Prefs::has("firstStartDone"))
        {
            Settings::Graphics::setLevel(Settings::QualitySetting::Overall,
                                         Settings::Graphics::recommendedLevel());
            Settings::save();
            Storage::Prefs::setBool("firstStartDone", true);   // written within 2 s
        }

        if (Storage::SaveGame::exists("main"))
        {
            auto save = Storage::SaveGame::load("main");
            highScore = int(save.number("highScore"));
        }
    }

    void addScore(int points)
    {
        score += points;
        if (score > highScore)
        {
            highScore = score;
            auto save = Storage::SaveGame::create("main");
            save.setNumber("highScore", highScore);
            save.write();
        }
    }

    // Net events live in Net::Session. A class gets them by overriding.
    void onPlayerJoined(Gameplay::Player player) override
    {
        ++players;
        Core::Log::info("Player joined: " + player.name());
    }
    void onPlayerLeft(Gameplay::Player) override { --players; }
};
```

### Python

```python
import Engine
from Engine.Settings import QualitySetting

class MyGameInstance(Engine.Scripting.GameInstance):
    score = 0
    highScore = 0

    def onBeginPlay(self):
        if not Engine.Storage.Prefs.has("firstStartDone"):
            Engine.Settings.Graphics.setLevel(QualitySetting.Overall,
                                              Engine.Settings.Graphics.recommendedLevel())
            Engine.Settings.save()
            Engine.Storage.Prefs.setBool("firstStartDone", True)

        if Engine.Storage.SaveGame.exists("main"):
            self.highScore = int(Engine.Storage.SaveGame.load("main").number("highScore"))

    def addScore(self, points):
        self.score += points
        if self.score > self.highScore:
            self.highScore = self.score
            save = Engine.Storage.SaveGame.create("main")
            save.setNumber("highScore", self.highScore)
            save.write()

    def onPlayerJoined(self, player):
        Engine.Core.Log.info("Player joined: " + player.name())
```

### Reaching the Game Instance from elsewhere

```python
gi = Engine.Scripting.gameInstance()                      # an Object
gi.addScore(100)                                           # Python: call the method directly
Engine.Scripting.HorizonCode.watchVariable(self.entity, gi, "score")   # then onChanged_score fires
```

### HorizonCode

The class "MyGameInstance" derives from Game Instance.

- **Event BeginPlay** → `Has (Prefs)` [STO] → Branch.
  - False → `Recommended Level` [SET] → `Set Level` [SET] (area Overall) → `Save Settings` [SET] → `Set Bool (Prefs)` [STO].
- **Event On Player Joined** (from Net::Session, NET stripe) → `Get Name` on the player pin → `Log` [CORE].
- The **Add Score** function is a normal class function. Other graphs call it through "Get Game Instance" → "Cast to MyGameInstance" → "Add Score".

## 2. Player (PlayerCharacter)

Moving, looking and jumping go through input actions. The player checks the ground ahead without hitting itself, plays a sound on collision and gives points.

### C++

```cpp
class MyPlayer : public Gameplay::PlayerCharacter               // (proposal: native class base)
{
    Content::Asset<Audio::AudioClip> hitSound = Content::Assets::load<Audio::AudioClip>("Sounds/Hit");

    void onTick(float dt) override
    {
        const Vec2 move = Input::Actions::axis2D("Move");
        const Vec2 look = Input::Actions::axis2D("Look");
        Gameplay::Locomotion::move(*this, Vec3{move.x, 0, move.y});
        Gameplay::Locomotion::look(*this, look.x, look.y);     // pitch is applied

        if (Input::Actions::wasPressed("Jump") && movement().isGrounded())
            locomotion().jump();                                // authored jump speed

        // Ground check 2 m ahead; the character itself is excluded.
        const Vec3 ahead = transform().worldPosition() + transform().forward() * 2.0f;
        const auto hit = Physics::Query::raycast(ahead, Vec3{0, -1, 0}, 5.0f,
                                                 Physics::CollisionMask::All, { *this });
        if (!hit.hit)
            Rendering::Camera::playShake(Rendering::Camera::ShakePreset::Small);
    }

    // Physics event, from Physics::Body.
    void onCollisionEnter(Entity other, const Physics::Contact& contact) override
    {
        auto [sound, ok] = Audio::Playback::playAt(hitSound, contact.point);
        if (ok) sound.setVolume(0.8f);

        if (other.hasTag("Coin"))
        {
            Scripting::gameInstance().as<MyGameInstance>().addScore(10);
            other.destroy();
        }
    }
};
```

### Python

```python
import Engine
from Engine import Vec3
from Engine.Physics import CollisionMask

class MyPlayer(Engine.Gameplay.PlayerCharacter):
    def onBeginPlay(self):
        self.hitSound = Engine.Content.Assets.load("Sounds/Hit")

    def onTick(self, dt):
        move = Engine.Input.Actions.axis2D("Move")
        look = Engine.Input.Actions.axis2D("Look")
        self.locomotion().move(Vec3(move.x, 0, move.y))
        self.locomotion().look(look.x, look.y)

        if Engine.Input.Actions.wasPressed("Jump") and self.movement().isGrounded():
            self.locomotion().jump()

        ahead = self.transform().worldPosition() + self.transform().forward() * 2.0
        hit = Engine.Physics.Query.raycast(ahead, Vec3(0, -1, 0), 5.0,
                                           CollisionMask.All, excluded=[self])
        if not hit.hit:
            Engine.Rendering.Camera.playShake(Engine.Rendering.Camera.ShakePreset.Small)

    def onCollisionEnter(self, other, contact):
        sound, ok = Engine.Audio.Playback.playAt(self.hitSound, contact.point)
        if ok:
            sound.setVolume(0.8)
        if other.hasTag("Coin"):
            Engine.Scripting.gameInstance().addScore(10)
            other.destroy()
```

### Lua

```lua
local Player = {}

function Player:onTick(dt)
    local move = Engine.Input.Actions.axis2D("Move")
    self:locomotion():move(Engine.Vec3(move.x, 0, move.y))
    if Engine.Input.Actions.wasPressed("Jump") and self:movement():isGrounded() then
        self:locomotion():jump()
    end
end

function Player:onCollisionEnter(other, contact)
    local sound, ok = Engine.Audio.Playback.playAt(self.hitSound, contact.point)
    if other:hasTag("Coin") then
        Engine.Scripting.gameInstance():addScore(10)
        other:destroy()
    end
end

return Player
```

### HorizonCode

- **Event Tick**:
  - `Axis 2D` [INP] (action dropdown: Move) → `Move` [GAME] with Target Self.
  - `Was Pressed` [INP] (Jump) AND `Is Grounded` [GAME] → Branch → `Jump` [GAME]. The speed pin stays empty, so the authored speed is used.
  - `Raycast` [PHY]: the Excluded pin takes an array, here "Make Array" ← Self.
- **Event On Collision Enter** (PHY stripe):
  - `Play Sound At` [AUD]. The sound pin is a dropdown that lists only sound assets. It outputs Sound and Success.
  - → Branch on `Has Tag` → `Get Game Instance` → Cast → `Add Score` → `Destroy` on Other.

### Python: the Player class (respawn)

The engine creates one `Player` per local player on its own. A project class is optional; this one respawns the character three seconds after it was destroyed. Couch co-op = several instances of this one class.

```python
import Engine

class MyPlayer(Engine.Gameplay.Player):
    def onBeginPlay(self):
        self.respawn()

    def respawn(self):
        start = Engine.World.Entity.findByName("PlayerStart")        # an Entity placed in the level
        character = Engine.World.Entity.spawnClass("Characters/Hero", start.transform().worldPosition())
        self.possess(character)

    def onPossessed(self, character):
        Engine.Core.Log.info("Player %d controls %s" % (self.index(), character.name()))

    def onCharacterDestroyed(self, character):
        Engine.Core.Timer.after(3.0, self.respawn)
```

## 3. UI: options menu (widget script)

The menu offers upscaling only with what the machine can do, a quality dropdown, a volume slider per bus, the window mode and the resolution.

### Python

```python
import Engine
from Engine.Rendering import DLSS, FSR, MetalFX
from Engine.Settings import QualitySetting, QualityLevel, WindowMode

class OptionsMenu(Engine.UI.Widget):
    def onConstruct(self):
        # Upscaler: offer only the technologies that are available.
        options = ["Off"]
        if DLSS.Upscaling.isAvailable():    options.append("DLSS")
        if FSR.Upscaling.isAvailable():     options.append("FSR")
        if MetalFX.Upscaling.isAvailable(): options.append("MetalFX")
        self.element("UpscalerList").setItems(options)

        # Volume sliders, one per bus of the project.
        rowTemplate = Engine.Content.Assets.load("UI/VolumeRow")   # Asset<Widget>
        for bus in Engine.Settings.Audio.buses():
            row = self.element("VolumeList").addChild(rowTemplate)   # the element grafts the widget asset under itself
            row.element("Label").setText(bus.name())
            row.element("Slider").setValue(Engine.Settings.Audio.volume(bus))

        # Resolution only matters in exclusive fullscreen.
        self.element("ResolutionList").setVisible(
            Engine.Settings.Display.windowMode() == WindowMode.Fullscreen)

    # UI events live in UI::Widget and name the element that sent them.
    def onSelectionChanged(self, element, index):
        if element.name() == "UpscalerList":
            choice = element.selectedText()
            if choice == "DLSS":
                modes = DLSS.Upscaling.availableModes()
                DLSS.Upscaling.setMode(modes[-1] if DLSS.DLSSUpscalingMode.Quality not in modes
                                       else DLSS.DLSSUpscalingMode.Quality)
            elif choice == "FSR":
                FSR.Upscaling.setMode(FSR.FSRUpscalingMode.Quality)
            elif choice == "MetalFX":
                MetalFX.Upscaling.setMode(MetalFX.MetalFXUpscalingMode.Quality)
            else:
                DLSS.Upscaling.setMode(DLSS.DLSSUpscalingMode.Off)   # Off on any technology switches upscaling off
        elif element.name() == "QualityList":
            Engine.Settings.Graphics.setLevel(QualitySetting.Overall, QualityLevel(index))

    def onValueChanged(self, element, value):
        if element.name() == "Slider":
            bus = Engine.Audio.AudioBus(element.parent().element("Label").text())
            Engine.Settings.Audio.setVolume(bus, value)

    def onClicked(self, element):
        if element.name() == "ApplyButton":
            Engine.Settings.save()
            self.element("Root").animate(Engine.UI.WidgetProperty.Opacity, 0.0, 0.25, Engine.UI.UIEase.Linear)
        elif element.name() == "ResetButton":
            Engine.Settings.reset()

    def onAnimationFinished(self, element, property):
        if property == Engine.UI.WidgetProperty.Opacity:
            self.hide()
```

### HUD (C++) with a game-instance variable

A widget is an `Object`, so it can subscribe itself.

```cpp
class Hud : public UI::Widget
{
    void onConstruct() override
    {
        Scripting::HorizonCode::watchVariable(*this, Scripting::gameInstance(), "score");
    }
    void onChanged_score(Entity source, const Core::Value& oldValue, const Core::Value& newValue) override   // fires when the score changes
    {
        element("ScoreText").setText("Score: " + std::to_string(int(newValue.number())));
    }
};
```

## What the examples assume and is not decided yet

- The script root name `Engine` for Python and Lua (decided, see README).
- Rows added for these examples (marked "new (owner)" in the module files). Several need engine work first: entity tags (no tag component exists), `Physics::Contact` (the collision event holds only the entity pair), the `WidgetElement` setters, and native class bases for `GameInstance`, `Player`, `PlayerCharacter` and `Widget`, shake assets (`Asset<CameraShake>`), and the `Player` events `onPossessed` / `onCharacterDestroyed`. Each row's Notes says which.
- The sound asset type is `Asset<AudioClip>`; there is no `SoundAsset` type.
- `ShakePreset` (Small, Medium, Large, Explosion) is provisional; names and values can still change.
- The Player example passes a callable to `Core.Timer.after(seconds, callable)`. The Timer row today returns a handle and fires `onTimer`; a callback overload for scripts is a proposal.

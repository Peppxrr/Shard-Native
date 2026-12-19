// Everything the pages can ask of the application, in one header.
//
// Rules for callers:
//   - UI thread only. Nothing here blocks: getters return cached values, work
//     happens elsewhere and reports through its callback or a signal, both on
//     the UI thread.
//   - A callback runs exactly once, also on failure and on shutdown. The error
//     text of a failed Result is written for the user.
//   - Signals carry the new value. Keep the returned Subscription for as long
//     as the handler may run.
//   - All paths and texts are UTF-8.
//
// createFakeServices() (fake_services.h) implements the same interfaces in
// memory for page development, screenshots and tests.
//
// What is deliberately not here: the update flow (ui/src/update), themes
// (ui/src/themes), playback and export (shard/media, shard-export) and window
// controls (the window owns minimise/maximise/close).
#pragma once

#include "platform/keyboard_hook.h"
#include "platform/popup.h"
#include "services/async.h"

#include "shard/contract/events.h"
#include "shard/contract/rpc.h"
#include "shard/contract/settings.h"
#include "shard/media/previews.h"
#include "shard/media/types.h"
#include "shard/policy/storage_policy.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::services {

// ---------------------------------------------------------------------------
// Core: the capture process and its connection
// ---------------------------------------------------------------------------

enum class CorePhase {
  Stopped,    // not started yet, or shut down
  Starting,   // first launch; nothing is wrong
  Ready,      // connected
  Restarting, // lost the core, a restart is scheduled or running
  Failed,     // gave up; `message` says why, restart() tries again
};

struct CoreStatus {
  CorePhase phase = CorePhase::Stopped;
  int restarts = 0;    // consecutive crashes since the last good connection
  std::string message; // last failure, empty while everything is fine
  std::string version;
  bool elevated = false;           // running with Recording priority
  std::string launchMode = "none"; // none | normal | task (Recording priority) | fallback
};

class CoreService {
public:
  virtual ~CoreService() = default;

  virtual const CoreStatus& status() const = 0;
  // Last full state the core reported, kept current by its events.
  virtual const contract::CoreState& state() const = 0;
  // Orderly stop and start, also after Failed.
  virtual void restart() = 0;
  // Any RPC by name. Prefer the typed calls on the other services; this one is
  // for the developer console and tests.
  virtual void call(const std::string& method, nlohmann::json params, Callback<nlohmann::json> done,
                    std::chrono::milliseconds timeout = std::chrono::seconds(20)) = 0;

  Signal<CoreStatus> statusChanged;
  Signal<contract::CoreState> stateChanged;
  Signal<contract::CoreEvent> event; // raw, in arrival order
};

// ---------------------------------------------------------------------------
// Capture
// ---------------------------------------------------------------------------

struct CaptureSubject {
  std::string kind = "none";   // monitor | game | none
  std::string title;           // the game, or "Desktop"; empty for none
  std::string exe;             // games, as far as detection knows it
  std::string gameId;
  std::string icon;            // image file; empty while unknown or when there is none
  std::string method = "none"; // the core's name; captureMethodLabel() makes it readable
  std::string methodReason;    // the core's reason code, e.g. "vkcapture_not_enabled"
  int width = 0;               // captured picture, 0 = not known yet
  int height = 0;
  double fps = 0;              // what the capture runs at
  bool elevated = false;       // runs as administrator
  bool operator==(const CaptureSubject&) const = default;
};

// Frames lost while capturing. Epoch milliseconds; bufferLoss() places them on
// the buffer's own timeline.
struct LossSpan {
  double start = 0;
  double end = 0;
  double frames = 0;
  std::string cause; // perfCauseLabel()
  bool operator==(const LossSpan&) const = default;
};

// Something the Capture page should say. `id` is stable, for styling and tests:
// dropping-frames | no-picture | screen-capture | elevated-game | slow-drive
struct CaptureNotice {
  std::string id;
  bool warning = false;
  std::string text;
  std::string detail; // tooltip or second line, may be empty
  bool operator==(const CaptureNotice&) const = default;
};

struct CaptureStatus {
  bool available = false; // core connected
  CaptureSubject subject;

  bool replayActive = false;
  double bufferedSeconds = 0;
  double bufferedBytes = 0;
  double maxSeconds = 0;       // configured length of the buffer
  double bufferedAt = 0;       // epoch ms the two numbers above are from
  std::vector<LossSpan> losses; // inside the buffer, oldest first

  bool recording = false;
  std::string recordingPath;
  double recordingStartedAt = 0; // epoch ms, 0 when not recording

  bool saving = false;  // a clip was asked for and is not on disk yet
  int pendingSaves = 0; // accepted by the core, from here or a hotkey

  std::vector<CaptureNotice> notices;
  std::optional<contract::PerfSession> session;
  std::optional<contract::PerfSample> latest;
};

struct VideoEncoderInfo {
  std::string id;
  std::string label;
  std::string codec;  // h264 | hevc | av1
  std::string vendor; // cpu | nvidia | amd | intel | vaapi
  bool hardware = false;
};

struct ProcessInfo {
  std::string exe; // lower case file name
  int pid = 0;
  std::string title; // a window title, may be empty
};

// One entry for each program, with a title if one of its processes has a window.
// Those with a window come first.
std::vector<ProcessInfo> distinctPrograms(std::vector<ProcessInfo> processes);

class CaptureService {
public:
  virtual ~CaptureService() = default;

  virtual const CaptureStatus& status() const = 0;
  // The last `seconds` of the replay buffer. The callback reports acceptance;
  // the finished clip arrives through LibraryService::clipAdded.
  virtual void saveClip(double seconds, StatusCallback done = {}) = 0;
  virtual void startRecording(StatusCallback done = {}) = 0;
  virtual void stopRecording(StatusCallback done = {}) = 0;
  virtual void toggleRecording(StatusCallback done = {}) = 0;

  virtual void listAudioDevices(Callback<std::vector<contract::AudioDeviceInfo>> done) = 0;
  // Falls back to the UI's own monitor list while the core is down.
  virtual void listMonitors(Callback<std::vector<contract::MonitorInfo>> done) = 0;
  virtual void listVideoEncoders(Callback<std::vector<VideoEncoderInfo>> done) = 0;
  // Running programs for "add a game" and per-application audio.
  virtual void listProcesses(Callback<std::vector<ProcessInfo>> done) = 0;

  virtual const contract::RecordingPriorityStatus& recordingPriority() const = 0;
  // Enabling shows one administrator prompt; both directions restart the core.
  virtual void setRecordingPriority(bool enabled, Callback<contract::RecordingPriorityStatus> done = {}) = 0;

  Signal<CaptureStatus> changed;
  Signal<contract::RecordingPriorityStatus> recordingPriorityChanged;
};

// ---------------------------------------------------------------------------
// Games
// ---------------------------------------------------------------------------

struct UserGame {
  std::string name;
  std::vector<std::string> executables;
  std::vector<std::string> installPaths;
  bool emulator = false;
};

class GamesService {
public:
  virtual ~GamesService() = default;

  virtual void list(Callback<std::vector<contract::GameInfo>> done) = 0;
  virtual void listIgnored(Callback<std::vector<std::string>> done) = 0;
  virtual void sessions(Callback<std::vector<contract::GameSessionInfo>> done) = 0;
  virtual void add(const UserGame& game, StatusCallback done = {}) = 0;
  virtual void update(const std::string& id, const UserGame& game, StatusCallback done = {}) = 0;
  // Removes a user game, or hides a discovered one.
  virtual void remove(const contract::GameInfo& game, StatusCallback done = {}) = 0;
  virtual void ignoreExe(const std::string& exe, StatusCallback done = {}) = 0;
  virtual void unignoreExe(const std::string& exe, StatusCallback done = {}) = 0;
  virtual void explain(const std::string& exe, Callback<contract::DetectionExplain> done) = 0;

  // Icon image files by game id / executable name. Missing entries have no
  // icon. The first call may take a while; results are cached on disk.
  virtual void icons(std::vector<contract::GameIconRequest> games, Callback<std::map<std::string, std::string>> done) = 0;
  virtual void appIcons(std::vector<std::string> executables, Callback<std::map<std::string, std::string>> done) = 0;

  Signal<> changed; // registry, ignore list or running sessions
};

// ---------------------------------------------------------------------------
// Library
// ---------------------------------------------------------------------------

enum class ImportFolder {
  MedalClips,        // imported as clips, game and time from Medal's layout
  MedalEditorExports // imported as edits
};

struct ClipAdded {
  contract::ClipRecord clip;
  std::string notice; // "Saved last 30 seconds", "Recording saved to library", ...
};

class LibraryService {
public:
  virtual ~LibraryService() = default;

  // Newest first. Filtering, sorting and labels: library_query.h.
  virtual const std::vector<contract::ClipRecord>& clips() const = 0;
  virtual bool loaded() const = 0; // false until the first scan finished

  virtual void rename(const std::string& id, const std::string& name, Callback<contract::ClipRecord> done = {}) = 0;
  // Moves the file to the recycle bin and drops it from the library.
  virtual void remove(const std::string& id, StatusCallback done = {}) = 0;
  virtual void setFavorite(const std::string& id, bool favorite, StatusCallback done = {}) = 0;

  // Adds a finished export as an edited clip of `game`.
  virtual void addExport(const std::string& path, const std::optional<std::string>& game,
                         Callback<contract::ClipRecord> done = {}) = 0;

  // Asks for a folder, then imports it. One import at a time.
  virtual void importFolder(ImportFolder kind, Callback<contract::LibraryImportResult> done = {}) = 0;
  virtual void cancelImport() = 0;

  // Audio tracks with the names the capture settings gave them.
  virtual void audioTracks(const std::string& id, Callback<std::vector<contract::AudioTrackInfo>> done) = 0;
  // Peaks (0..1) for one audio stream; stored in the library database, so a
  // clip is decoded once.
  virtual CancelToken waveform(const std::string& id, int streamIndex, int buckets,
                               Callback<contract::WaveformData> done) = 0;
  // `count` evenly spaced stills. A coarse set arrives first, then the gaps;
  // `frame` may run many times before `done`.
  virtual CancelToken filmstrip(const std::string& id, int count, int maxWidth, int maxHeight,
                                std::function<void(int index, const media::Image&)> frame, StatusCallback done = {}) = 0;

  virtual void revealInFolder(const std::string& id) = 0;
  virtual void openExternally(const std::string& id) = 0;
  // Puts the file itself on the clipboard, ready to paste into a chat.
  virtual void copyFile(const std::string& id, StatusCallback done = {}) = 0;
  // Call from the mouse-move that starts a drag, with the button still down.
  // Runs the system's drag loop and returns when it ends, as the platform
  // requires. False where the platform has no file drag source. Pages use
  // app::dragClipOut().
  virtual Result<bool> startDrag(const std::string& id) = 0;

  Signal<> changed;
  Signal<ClipAdded> clipAdded;
  Signal<contract::LibraryImportProgress> importProgress;
};

// ---------------------------------------------------------------------------
// Storage
// ---------------------------------------------------------------------------

class StorageService {
public:
  virtual ~StorageService() = default;

  virtual const policy::StorageStatus& status() const = 0;
  // Status for settings that are not saved yet.
  virtual void preview(const contract::StorageSettings& draft, Callback<policy::StorageStatus> done) = 0;
  // Runs a cleanup that paused for confirmation. `maxBytes` is the amount the
  // user saw; nothing is removed when more would have to go by now. Reports
  // the number of clips removed.
  virtual void cleanUpNow(double maxBytes, Callback<int> done = {}) = 0;
  virtual std::string defaultClipsFolder() const = 0;

  Signal<policy::StorageStatus> changed;
};

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

class SettingsService {
public:
  virtual ~SettingsService() = default;

  virtual const contract::Settings& get() const = 0;
  // Saves and applies everything: core, hotkeys, login item, storage. The
  // result is what was stored, which can differ from the request (replay
  // length and memory are reconciled). Recording priority is not changed here;
  // use CaptureService::setRecordingPriority.
  virtual void save(contract::Settings next, Callback<contract::Settings> done = {}) = 0;
  // Settings the running app only picks up on its next start.
  virtual bool needsRestart(const contract::Settings& draft) const = 0;

  // Empty result: the user closed the dialog.
  virtual void pickClipsFolder(Callback<std::string> done) = 0;
  virtual void pickClipSound(Callback<std::string> done) = 0;

  Signal<contract::Settings> changed;
};

// ---------------------------------------------------------------------------
// Hotkeys
// ---------------------------------------------------------------------------

struct HotkeyStatus {
  std::string id;
  std::string accelerator;
  bool ok = true;
  std::string error; // why it does not work, empty when ok
};

struct HotkeyCapture {
  enum class Kind {
    Pressing, // modifiers held so far; `accelerator` is a preview like "Ctrl+"
    Captured, // finished; `accelerator` can be saved
    Rejected, // a key that cannot be used; `error` says why, capture goes on
    Cancelled // Escape, cancelCapture(), or the keyboard could not be read
  };
  Kind kind = Kind::Cancelled;
  std::string accelerator;
  std::string error;
};

class HotkeyService {
public:
  virtual ~HotkeyService() = default;

  // One entry per configured hotkey.
  virtual const std::vector<HotkeyStatus>& status() const = 0;
  // Reads the next combination for the settings page. Hotkeys do nothing while
  // a capture runs, and the keys do not reach other programs.
  virtual void beginCapture(std::function<void(const HotkeyCapture&)> handler) = 0;
  virtual void cancelCapture() = 0;
  // Linux only: Wayland shows the keyboard to the focused window alone, so the
  // window passes its key events on while a capture runs. Windows key codes.
  virtual void windowKey(const platform::KeyPress&) {}
  // Turns all hotkeys off for a moment, e.g. while a key field has focus.
  virtual void suspend() = 0;
  virtual void resume() = 0;
  // The hotkey in `hotkeys` that already uses `accelerator`, ignoring
  // `exceptId`. Empty when it is free.
  virtual std::string conflict(const std::vector<contract::HotkeyEntry>& hotkeys, const std::string& accelerator,
                               const std::string& exceptId) const = 0;

  Signal<std::vector<HotkeyStatus>> changed;
};

// ---------------------------------------------------------------------------
// Sounds
// ---------------------------------------------------------------------------

class SoundService {
public:
  virtual ~SoundService() = default;

  // `path` empty: the built-in clip sound. Volume 0..1. Starts over when a
  // sound is still playing. Fails when the file cannot be decoded.
  virtual void preview(const std::string& path, double volume, StatusCallback done = {}) = 0;
  virtual void stop() = 0;
  virtual std::string defaultClipSoundPath() const = 0;
  // Extensions for the file picker, without dots.
  virtual const std::vector<std::string>& supportedExtensions() const = 0;
};

// ---------------------------------------------------------------------------
// System: desktop integration, notifications, locale
// ---------------------------------------------------------------------------

enum class ToastKind { Info, Error };
struct Toast {
  ToastKind kind = ToastKind::Info;
  std::string text;
  std::string detail; // the technical reason, may be empty
};

struct WindowState {
  bool visible = false;
  bool minimized = false;
  bool focused = false;
  bool operator==(const WindowState&) const = default;
};

enum class DateStyle {
  DateTime,    // "16 Dec 2026, 14:05"
  ShortDate,   // "16 Dec", with the year when it is not the current one
  Relative,    // "5m ago" for a day, then ShortDate
};

class SystemService {
public:
  virtual ~SystemService() = default;

  virtual std::string version() const = 0;
  virtual std::string platform() const = 0; // "windows" | "linux"
  // Region format of the operating system, not the display language.
  virtual std::string locale() const = 0;
  virtual std::string formatDate(double epochMs, DateStyle style) const = 0;

  // The window reports itself so notifications know whether the user can see
  // it, and dialogs have an owner. `nativeHandle` is an HWND on Windows.
  virtual void setMainWindow(void* nativeHandle) = 0;
  virtual void setWindowState(const WindowState& state) = 0;

  virtual void openFolder(const std::string& path, StatusCallback done = {}) = 0;
  virtual void openUrl(const std::string& url, StatusCallback done = {}) = 0;
  virtual void copyText(const std::string& text, StatusCallback done = {}) = 0;
  // Linux: whether the vkcapture Vulkan layer environment is active in this
  // session, so the setting can ask for a new login. Always true on Windows.
  virtual bool vkcaptureActive() const = 0;

  // Colours and sizes of the popup over games, for the theme.
  virtual void setPopupStyle(const platform::PopupStyle&) {}
  // Whether the window can go to the tray and come back from there. Without a
  // tray, closing the window ends the app whatever the setting says. On Linux
  // the tray can come and go.
  virtual bool hasTray() const { return true; }

  // Asks the application to end or start over; the app then runs its orderly
  // shutdown. Both can be refused with a reason, e.g. while recording.
  virtual void quit() = 0;
  virtual void restartApp(StatusCallback done = {}) = 0;

  Signal<Toast> toast;        // show in the window
  Signal<> showWindow;        // tray click, second start of the app
  Signal<> withoutTray;       // Linux: a window hidden in the tray would be lost
  Signal<> quitRequested;     // tray "Quit", session end, quit()
  Signal<bool> sessionEnding; // true: the system is shutting down now
};

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------

// Applied with filterConsoleLines() from dev_console.h.
struct ConsoleFilter {
  std::string source;   // "" = all, else core | core.stdout | core.stderr | app | rpc | event | updates
  std::string severity; // "" = all, else debug | info | warn | error
  std::string text;     // case-insensitive
};

class DiagnosticsService {
public:
  virtual ~DiagnosticsService() = default;

  // Retained lines, oldest first. Line id 0 is the notice that older lines
  // were dropped from memory.
  virtual std::vector<contract::DevConsoleLine> consoleHistory() const = 0;
  // Empties the view; the log file keeps everything.
  virtual void clearConsole() = 0;
  // A line of a part that is not behind these services, such as the updater.
  virtual void addConsoleLine(const contract::DevConsoleLine& line) = 0;
  // Asks for a file and writes the complete session log. An empty string means
  // the user closed the dialog.
  virtual void exportConsole(Callback<std::string> done = {}) = 0;

  // Once per second while capturing, up to an hour back, oldest first.
  virtual const std::vector<contract::PerfSample>& perfTimeline() const = 0;

  // Asks for a file and writes the zip people attach to bug reports: logs,
  // performance samples, system and capture facts. Clips appear by file name
  // only. An empty string means the dialog was closed.
  virtual void exportBundle(Callback<std::string> done = {}) = 0;
  // Copies a playback report: `sample` is what the player measured.
  virtual void copyPlaybackReport(const std::string& clipId, const nlohmann::json& sample, StatusCallback done = {}) = 0;

  // New console lines in batches, so a busy log does not repaint per line.
  Signal<std::vector<contract::DevConsoleLine>> consoleLines;
  Signal<contract::PerfSample> perfSample;
};

// ---------------------------------------------------------------------------

class AppServices {
public:
  virtual ~AppServices() = default;

  virtual CoreService& core() = 0;
  virtual CaptureService& capture() = 0;
  virtual GamesService& games() = 0;
  virtual LibraryService& library() = 0;
  virtual StorageService& storage() = 0;
  virtual SettingsService& settings() = 0;
  virtual HotkeyService& hotkeys() = 0;
  virtual SoundService& sounds() = 0;
  virtual SystemService& system() = 0;
  virtual DiagnosticsService& diagnostics() = 0;

  // Starts background work. Subscribe first to see everything from the start.
  virtual void start() = 0;
  // Orderly end: stops recording-relevant work, the core and the workers, then
  // reports. An error means the core did not confirm its shutdown; the app may
  // exit, but must not replace its own files.
  virtual void shutdown(StatusCallback done) = 0;
};

} // namespace shard::ui::services

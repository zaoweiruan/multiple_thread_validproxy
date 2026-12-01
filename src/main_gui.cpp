// src/main_gui.cpp — Pure GUI entry point (WIN32 subsystem)
// No CLI command handling. No console output (stdout/stderr are discarded by WIN32 subsystem).

#include "UIApp.h"
#include "Utils.h"
#include "Logger.h"
#include "ConfigReader.h"
#include "config/ActiveConfigPath.h"
#include "i18n/I18n.h"
#include "i18n/LogBanner.h"
#include "CrashHandler.h"
#include "XrayManager.h"
#include "version.h"
#include "service/DatabaseConnectionService.h"
#include "service/DatabaseBootstrap.h"
#include "service/CloudSyncService.h"
#include "service/UploadGate.h"
#include "net/WebDavClient.h"
#include "net/WebDavCredentials.h"
#include "config/ConfigFileStore.h"
#include "config/ConfigJsonParser.h"
#include "config/sections/LogConfigParser.h"
#include "FullConfigTemplateDAO.h"
#include "SqlQuery.h"
#include "config/StepRegistry.h"
#include "platform/ExitTlsGuard.h"

#include <sqlite3.h>
#include <windows.h>
#include <curl/curl.h>
#include <string>
#include <vector>
#include <filesystem>
#include <iostream>

// RAII guard for curl_global_init/cleanup — required before any libcurl function.
class CurlGlobalGuard {
public:
    CurlGlobalGuard() { curl_global_init(CURL_GLOBAL_ALL); }
    ~CurlGlobalGuard() { curl_global_cleanup(); }
    CurlGlobalGuard(const CurlGlobalGuard&) = delete;
    CurlGlobalGuard& operator=(const CurlGlobalGuard&) = delete;
};


namespace {

// ---------------------------------------------------------------------------
// Startup database bootstrap.
//
// Everything here runs BEFORE wxEntry(): there is no wxApp yet, so dialogs are
// plain Win32 MessageBoxW and any visible progress must be a raw Win32 window.
// ---------------------------------------------------------------------------

std::wstring utf8ToWide(const std::string& text) {
    if (text.empty()) {
        return std::wstring();
    }
    const int len = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                        static_cast<int>(text.size()), nullptr, 0);
    if (len <= 0) {
        return std::wstring();
    }
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), &out[0], len);
    return out;
}

bool envFlagSet(const char* name) {
    char buf[8] = {0};
    const DWORD n = GetEnvironmentVariableA(name, buf, static_cast<DWORD>(sizeof(buf)));
    return n > 0 && n < sizeof(buf) && buf[0] == '1';
}

// Yes/No, always foreground. `defaultNo` selects the safe button.
bool askYesNo(const std::wstring& text, const wchar_t* caption, bool defaultNo) {
    UINT flags = MB_YESNO | MB_ICONWARNING | MB_SETFOREGROUND;
    if (defaultNo) {
        flags |= MB_DEFBUTTON2;
    }
    return MessageBoxW(nullptr, text.c_str(), caption, flags) == IDYES;
}

void showInfo(const std::wstring& text, const wchar_t* caption) {
    MessageBoxW(nullptr, text.c_str(), caption, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
}

void showError(const std::wstring& text, const wchar_t* caption) {
    MessageBoxW(nullptr, text.c_str(), caption, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
}

// Minimal visible progress window for the long operations (162 MB quick_check,
// cross-volume backup). Best effort: if window creation fails we still hold the
// wait cursor, so the app never looks completely dead.
class ProgressWindow {
public:
    void show(const std::wstring& stage) {
        if (hwnd_ == nullptr) {
            const wchar_t* kClass = L"ValidproxyDbBootstrapProgress";
            WNDCLASSW wc = {};
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = kClass;
            wc.hCursor = LoadCursorW(nullptr, IDC_WAIT);
            RegisterClassW(&wc);
            hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClass,
                                    i18n::w(i18n::StrId::Startup_ProgressTitle),
                                    WS_POPUP | WS_BORDER, 200, 200, 320, 70, nullptr,
                                    nullptr, GetModuleHandleW(nullptr), nullptr);
            if (hwnd_ != nullptr) {
                ShowWindow(hwnd_, SW_SHOWNA);
            }
        }
        if (hwnd_ != nullptr) {
            RECT rc = {};
            GetClientRect(hwnd_, &rc);
            HDC dc = GetDC(hwnd_);
            if (dc != nullptr) {
                FillRect(dc, &rc, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
                SetBkMode(dc, TRANSPARENT);
                RECT textRc = rc;
                textRc.left += 12;
                DrawTextW(dc, stage.c_str(), -1, &textRc,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                ReleaseDC(hwnd_, dc);
            }
            UpdateWindow(hwnd_);
            MSG msg;
            while (PeekMessageW(&msg, hwnd_, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (cursorSet_ == false) {
            SetCursor(LoadCursorW(nullptr, IDC_WAIT));
            cursorSet_ = true;
        }
    }

    ~ProgressWindow() {
        if (hwnd_ != nullptr) {
            DestroyWindow(hwnd_);
        }
        if (cursorSet_) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        }
    }

private:
    HWND hwnd_ = nullptr;
    bool cursorSet_ = false;
};

// Patch config.json in place: only `database.path`, plus `sync.target_db` when it
// mirrored the old value. Never re-serialises AppConfig (unknown keys survive).
bool rewriteConfigPaths(const std::string& configPath, const std::string& oldPath,
                        const std::string& newPath, std::string& error) {
    try {
        config::ConfigFileStore store;
        const std::string raw = store.read(configPath);

        boost::system::error_code ec;
        boost::json::value root = boost::json::parse(raw, ec);
        if (ec || !root.is_object()) {
            error = ec ? ec.message() : "config.json is not a JSON object";
            return false;
        }

        boost::json::object& obj = root.as_object();

        // database.path (object form) — the parser also accepts a bare string; if
        // the user used that form we rewrite it in place as a string.
        boost::json::value* dbVal = obj.if_contains("database");
        if (dbVal == nullptr) {
            error = "config.json has no database section";
            return false;
        }
        bool pathWritten = false;
        if (dbVal->is_object()) {
            boost::json::object& db = dbVal->as_object();
            if (db.if_contains("path") != nullptr) {
                db["path"] = newPath;
                pathWritten = true;
            }
        }
        if (!pathWritten && dbVal->is_string()) {
            *dbVal = newPath;
            pathWritten = true;
        }
        if (!pathWritten) {
            error = "config.json has no database.path";
            return false;
        }

        // sync.target_db: only when it pointed at the old database.
        boost::json::value* syncVal = obj.if_contains("sync");
        if (syncVal != nullptr && syncVal->is_object()) {
            boost::json::object& sync = syncVal->as_object();
            boost::json::value* target = sync.if_contains("target_db");
            if (target != nullptr && target->is_string() &&
                std::string(target->as_string().c_str()) == oldPath) {
                *target = newPath;
            }
        }

        store.write(configPath, boost::json::serialize(root));
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

// Runs the probe -> prompt -> create -> rewrite -> reopen state machine.
// Returns true when a usable database path has been established. On return
// `freshCreated` is true when this call created or rebuilt an empty database
// (PromptCreate / PromptRebuild succeeded), so the caller can auto-pull cloud
// subscriptions into the new database.
bool bootstrapDatabase(const std::string& exeDir, const std::string& configPath,
                       config::AppConfig& appConfig, bool& freshCreated) {
    freshCreated = false;
    const bool autoCreate = envFlagSet("VALIDPROXY_DB_AUTOCREATE");
    const bool autoRebuild = envFlagSet("VALIDPROXY_DB_AUTOREBUILD");

    for (int pass = 0; pass < 4; ++pass) {
        std::string dbPath = appConfig.database_path;
        const service::DbInspection insp = service::DatabaseBootstrap::inspect(dbPath);
        const service::DbStartupAction action = service::dbStartupAction(insp.probe);

        switch (action) {
            case service::DbStartupAction::Continue:
                return true;

            case service::DbStartupAction::Abort: {
                std::wstring text;
                if (insp.probe == service::DbProbe::BusyOrLocked) {
                    text = i18n::wf(i18n::StrId::Startup_DbBusy, { utf8ToWide(dbPath) });
                } else if (insp.probe == service::DbProbe::WALReadOnlyBlocked) {
                    text = i18n::wf(i18n::StrId::Startup_DbDirNotWritable,
                                   { utf8ToWide(dbPath) });
                } else {
                    text = i18n::wf(i18n::StrId::Startup_DbPathInaccessible,
                                   { utf8ToWide(dbPath), utf8ToWide(insp.detail) });
                }
                showError(text, i18n::w(i18n::StrId::Startup_Title_DbUnavailable));
                Logger::write("database bootstrap aborted: probe=" +
                                      std::to_string(static_cast<int>(insp.probe)) +
                                      " path=" + utils::toWindowsPath(dbPath),
                              LogLevel::WARN);
                return false;
            }

            case service::DbStartupAction::PromptRecover: {
                const std::wstring text = i18n::wf(
                        i18n::StrId::Startup_RecoverPrompt,
                        { utf8ToWide(dbPath), utf8ToWide(insp.backupPath) });
                if (!askYesNo(text,
                              i18n::w(i18n::StrId::Startup_Title_RestoreBackup),
                              /*defaultNo=*/true)) {
                    // Rename to .orphan so it can never be mistaken for recovered data.
                    const std::string orphan =
                            insp.backupPath.substr(0, insp.backupPath.find(".bak.")) +
                            ".orphan." + service::DatabaseBootstrap::backupTimestamp();
                    std::error_code ec;
                    std::filesystem::rename(insp.backupPath, orphan, ec);
                    Logger::write("database bootstrap: backup kept as " +
                                          utils::toWindowsPath(orphan),
                                  LogLevel::INFO);
                    appConfig.database_path = dbPath;
                    continue;  // re-probe: now MissingFile
                }
                std::string err;
                if (!service::DatabaseBootstrap::restoreFromBackup(insp.backupPath, dbPath,
                                                                   err)) {
                    showError(i18n::wf(i18n::StrId::Startup_RestoreFailed,
                                                { utf8ToWide(err) }),
                              i18n::w(i18n::StrId::Startup_Title_RestoreBackup));
                    return false;
                }
                showInfo(i18n::wf(i18n::StrId::Startup_Restored,
                                          { utf8ToWide(insp.backupPath) }),
                         i18n::w(i18n::StrId::Startup_Title_RestoreBackup));
                appConfig.database_path = dbPath;
                continue;
            }

            case service::DbStartupAction::PromptCreate: {
                std::string target;
                std::string gateError;
                if (!service::DatabaseBootstrap::mayCreateAt(exeDir, dbPath, target,
                                                             gateError)) {
                    showError(i18n::wf(i18n::StrId::Startup_CreateRefused,
                                              { utf8ToWide(gateError) }),
                              i18n::w(i18n::StrId::Startup_Title_CreateDatabase));
                    Logger::write("database bootstrap: mayCreateAt refused: " + gateError,
                                  LogLevel::ERR);
                    return false;
                }

                const bool samePath = (target == dbPath);
                std::wstring text;
                if (samePath) {
                    text = i18n::wf(i18n::StrId::Startup_CreatePromptSame,
                                   { utf8ToWide(insp.detail), utf8ToWide(dbPath) });
                } else {
                    text = i18n::wf(i18n::StrId::Startup_CreatePromptOther,
                                   { utf8ToWide(insp.detail), utf8ToWide(dbPath),
                                     utf8ToWide(target) });
                }

                if (!autoCreate &&
                    !askYesNo(text, i18n::w(i18n::StrId::Startup_Title_CreateDatabase),
                              /*defaultNo=*/false)) {
                    showInfo(i18n::w(i18n::StrId::Startup_FixConfigPath),
                             i18n::w(i18n::StrId::Startup_Title_CreateDatabase));
                    return false;
                }

                std::string createError;
                bool created = false;
                {
                    ProgressWindow progress;
                    progress.show(i18n::w(i18n::StrId::Startup_Creating));
                    created = service::DatabaseBootstrap::create(target, createError);
                }
                if (!created) {
                    showError(i18n::wf(
                                      i18n::StrId::Startup_CreateFailed,
                                      { utf8ToWide(target), utf8ToWide(createError) }),
                              i18n::w(i18n::StrId::Startup_Title_CreateDatabase));
                    Logger::write("database bootstrap: create failed: " + createError,
                                  LogLevel::ERR);
                    return false;
                }
                freshCreated = true;

                if (!samePath) {
                    std::string rewriteError;
                    if (!rewriteConfigPaths(configPath, dbPath, target, rewriteError)) {
                        Logger::write("database bootstrap: config rewrite failed: " +
                                              rewriteError,
                                      LogLevel::WARN);
                        showInfo(i18n::wf(i18n::StrId::Startup_ConfigNotUpdated,
                                          { utf8ToWide(rewriteError), utf8ToWide(target) }),
                                 i18n::w(i18n::StrId::Startup_Title_CreateDatabase));
                    }
                }
                appConfig.database_path = target;
                Logger::write("database bootstrap: created " + utils::toWindowsPath(target) +
                                      " (probe=" +
                                      std::to_string(static_cast<int>(insp.probe)) + ")",
                              LogLevel::REPORT);
                showInfo(i18n::wf(i18n::StrId::Startup_Created, { utf8ToWide(target) }),
                         i18n::w(i18n::StrId::Startup_Title_CreateDatabase));
                continue;
            }

            case service::DbStartupAction::PromptRebuild: {
                const std::string victim = dbPath;

                std::wstring head;
                if (insp.probe == service::DbProbe::MissingCoreTables) {
                    head = i18n::w(i18n::StrId::Startup_RebuildHeadMissingTables);
                } else if (insp.probe == service::DbProbe::WalPending) {
                    head = i18n::w(i18n::StrId::Startup_RebuildHeadWalPending);
                } else {
                    head = i18n::w(i18n::StrId::Startup_RebuildHeadNotSqlite);
                }

                std::string target = service::DatabaseBootstrap::defaultTargetPath(
                        exeDir, dbPath);
                const std::wstring text = i18n::wf(
                        i18n::StrId::Startup_RebuildPrompt,
                        { head, utf8ToWide(insp.detail), utf8ToWide(victim),
                          utf8ToWide(target) });

                if (!autoRebuild &&
                    !askYesNo(text, i18n::w(i18n::StrId::Startup_Title_RebuildDatabase),
                              /*defaultNo=*/true)) {
                    if (insp.probe == service::DbProbe::WalPending) {
                        showInfo(i18n::w(i18n::StrId::Startup_WalCannotRecover),
                                 i18n::w(i18n::StrId::Startup_Title_RebuildDatabase));
                    }
                    return false;
                }

                std::string bak;
                {
                    ProgressWindow progress;
                    progress.show(i18n::w(i18n::StrId::Startup_BackingUp));
                    if (!service::DatabaseBootstrap::backupFile(victim, bak)) {
                        showError(i18n::wf(i18n::StrId::Startup_BackupFailed,
                                                  { utf8ToWide(victim) }),
                                  i18n::w(i18n::StrId::Startup_Title_RebuildDatabase));
                        return false;
                    }

                    progress.show(i18n::w(i18n::StrId::Startup_Rebuilding));
                    std::string createError;
                    if (!service::DatabaseBootstrap::create(target, createError)) {
                        std::string restoreError;
                        const bool restored = service::DatabaseBootstrap::restoreFromBackup(
                                bak, victim, restoreError);
                        showError(restored
                                          ? i18n::wf(i18n::StrId::Startup_RebuildFailedRestored,
                                                     { utf8ToWide(createError) })
                                          : i18n::wf(i18n::StrId::Startup_RebuildFailedManual,
                                                     { utf8ToWide(createError),
                                                       utf8ToWide(bak) }),
                                  i18n::w(i18n::StrId::Startup_Title_RebuildDatabase));
                        return false;
                    }
                }
                freshCreated = true;

                service::DatabaseBootstrap::removeBackup(bak);

                if (target != dbPath) {
                    std::string rewriteError;
                    if (!rewriteConfigPaths(configPath, dbPath, target, rewriteError)) {
                        Logger::write("database bootstrap: config rewrite failed: " +
                                              rewriteError,
                                      LogLevel::WARN);
                    }
                }
                appConfig.database_path = target;
                Logger::write("database bootstrap: rebuilt " + utils::toWindowsPath(target) +
                                      " from " + utils::toWindowsPath(bak),
                              LogLevel::REPORT);
                showInfo(i18n::wf(i18n::StrId::Startup_Rebuilt,
                                          { utf8ToWide(target), utf8ToWide(bak) }),
                         i18n::w(i18n::StrId::Startup_Title_RebuildDatabase));
                continue;
            }
        }
    }

    showError(i18n::w(i18n::StrId::Startup_InternalLoop),
              i18n::w(i18n::StrId::Startup_Title_DbUnavailable));
    return false;
}

} // namespace

int main(int argc, char* argv[]) {
    crash::installHandler();
    std::string exeDir = utils::getExecutableDir();
    std::string configPath = (std::filesystem::path(exeDir) / "config.json").string();

    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "-c" || arg == "--config") {
            if (++i < argc) {
                std::filesystem::path fp(argv[i]);
                if (fp.is_relative()) {
                    fp = std::filesystem::path(exeDir) / fp;
                }
                configPath = fp.lexically_normal().string();
            }
        }
    }

    CurlGlobalGuard curlGuard;  // RAII guard — curl_global_init before any libcurl call

    // Create log directory
    std::filesystem::path logDir = std::filesystem::path(exeDir) / "log";
    if (!std::filesystem::exists(logDir)) {
        std::filesystem::create_directory(logDir);
    }

    // Pre-parse the "log" section BEFORE Logger::init so the file level from
    // config.json takes effect from the very first log write. ConfigReader::load()
    // itself writes DEBUG SQL diagnostics, so the level must already be applied
    // before load() runs (otherwise INFO/DEBUG lines below the configured
    // file_level would be written to the log file).
    try {
        config::ConfigFileStore fileStore;
        std::string jsonStr = fileStore.read(configPath);
        config::ConfigJsonParser jsonParser;
        boost::json::value root = jsonParser.parse(jsonStr);
        if (!root.is_null() && root.is_object()) {
            config::AppConfig preConfig;
            config::LogConfigParser logParser;
            logParser.parse(root, preConfig, exeDir);
            Logger::init(logDir.string(), "ui",
                         Logger::stringToLevel(preConfig.log_file_level),
                         Logger::stringToLevel(preConfig.log_console_level));
            Logger::setFileEnabled(preConfig.log_enabled);
        } else {
            // Empty/invalid JSON: fall back to default levels (file DEBUG / console INFO)
            Logger::init(logDir.string(), "ui");
        }
    } catch (...) {
        // Config file missing or unreadable: fall back to default levels
        Logger::init(logDir.string(), "ui");
    }

    // Initialize Logger FIRST (before load / DB open), so ConfigReader::load()
    // can log diagnostics and any early failure is visible in the log file.
    Logger::write("gui entry: Logger::init completed", LogLevel::INFO);
    Logger::setConsoleEnabled(false);

    // Load configuration
    // R1: config.json missing -> pull it from WebDAV. Credentials are embedded at
    // build time (scripts/provision_webdav_secret.py); when they are absent this
    // is a no-op and the existing "configuration missing" error path still runs.
    {
        std::error_code cfgEc;
        if (!std::filesystem::exists(configPath, cfgEc)) {
            net::WebDavCredentials credentials;
            std::string credError;
            if (!net::WebDavCredentialsStore::load(credentials, credError)) {
                Logger::write("startup: config.json missing; " + credError, LogLevel::WARN);
            } else {
                net::WebDavClient webdavClient(credentials, "https://dav.jianguoyun.com/dav/");
                const service::CloudSyncResult pulled =
                        service::CloudSyncService::pullConfigOnly(webdavClient, "validproxy",
                                                                  configPath);
                Logger::write("startup: " + (pulled.ok ? pulled.detail : pulled.error),
                              pulled.ok ? LogLevel::REPORT : LogLevel::WARN);
            }
        }
    }

    std::optional<config::AppConfig> appConfig = config::ConfigReader::load(configPath);
    if (!appConfig) {
        Logger::write("Failed to load configuration file: " + utils::toWindowsPath(configPath), LogLevel::ERR);
        Logger::close();
        return 1;
    }

    // 发布进程级生效配置路径（-c/--config），保证 saveConfig / ConfigDialog 落到同一文件。
    config::setActiveConfigPath(configPath);

    // 启动语言：仅 config.ui.language → 内置 zh-CN；无环境变量覆盖层。
    i18n::setLanguage(i18n::resolveStartupLanguage(appConfig->ui.language));

    // 会话语言横幅 + 跨会话语言变更分隔线（语言中立，写入本日志文件开头）。
    i18n::LogBanner::writeSessionBanner(logDir.string(), Logger::getFilePath(),
                                       i18n::languageCode(i18n::language()));

    // Apply config-specified log levels
    Logger::setFileEnabled(appConfig->log_enabled);
    Logger::setFileLevel(Logger::stringToLevel(appConfig->log_file_level));
    Logger::setConsoleLevel(Logger::stringToLevel(appConfig->log_console_level));

    // Log version info
    Logger::write(std::string(APP_NAME) + " v" + APP_VERSION + " (" + APP_GIT_TAG + ")", LogLevel::REPORT);
    Logger::write(std::string("Build: ") + APP_BUILD_TYPE + " | " + APP_BUILD_TIME, LogLevel::REPORT);
    Logger::write(std::string("Compiler: ") + __VERSION__ + " | ABI: " + APP_CRT_ABI, LogLevel::REPORT);
    // Evidence for the upload gate: whether VALIDPROXY_UPLOAD_TOKEN matched the
    // compiled-in value decides if the "upload to cloud" menu item is enabled.
    Logger::write(std::string("Upload gate: ") +
                          (service::isUploadEnabled() ? "enabled" : "disabled "
                           "(VALIDPROXY_UPLOAD_TOKEN absent or mismatched)"),
                  LogLevel::REPORT);

    // Bootstrap the database: read-only probe -> prompt -> create/rebuild -> rewrite.
    // This replaces the old behaviour where SQLITE_OPEN_CREATE silently produced a
    // 0-byte database (and later blew up with "no such table" everywhere).
    bool freshCreated = false;
    if (!bootstrapDatabase(exeDir, configPath, *appConfig, freshCreated)) {
        Logger::close();
        return 1;
    }

    service::DatabaseConnectionService dbService;
    sqlite3* db = dbService.open(appConfig->database_path,
                                 service::OpenMode::ReadWriteExisting);
    if (!db) {
        std::wstring errMsg = L"Failed to open database.\n\nDatabase path:\n" +
                              utf8ToWide(utils::toWindowsPath(appConfig->database_path));
        showError(errMsg, i18n::w(i18n::StrId::Startup_Title_DbUnavailable));
        Logger::close();
        return 1;
    }

    // Template seeds come from schema_init.sql now. Re-running the C++ seeder would
    // write rows whose BundleChain is empty, so only the missing-table DDL runs.
    {
        db::FullConfigTemplateDAO configTemplateDao(db);
        configTemplateDao.createTableIfNotExists();
    }

    // Seed default SQL query library entries if table is empty
    {
        db::SqlQueryDAO sqlQueryDao(db);
        sqlQueryDao.createTableIfNotExists();
        sqlQueryDao.seedDefaults(appConfig->sql_query, appConfig->sql_by_subid);
    }

    // Register all ConfigPipeline step handlers
    config::registerAllStepHandlers();

    // When this startup created or rebuilt an empty database, pull subscriptions
    // from the cloud so the new database is populated instead of forcing a manual
    // import. Best-effort: any failure (no WebDAV credentials, network down, no
    // remote subscriptions.json) is logged and never blocks startup.
    if (freshCreated) {
        const service::CloudSyncResult syncResult =
                service::CloudSyncService::pullSubscriptionsInto(db, "validproxy");
        if (syncResult.ok) {
            Logger::write("fresh-db cloud sync: " + syncResult.detail, LogLevel::REPORT);
        } else {
            Logger::write("fresh-db cloud sync skipped: " + syncResult.error,
                          LogLevel::WARN);
        }
    }

    // Strip non-wxWidgets flags from argv before passing to wxEntry
    // (-ui, --ui, --gui are CLI-legacy flags from the old hybrid binary)
    std::vector<char*> wxArgv;
    wxArgv.reserve(argc);
    wxArgv.push_back(argv[0]);
    for (int i = 1; i < argc; ++i) {
        std::string a(argv[i]);
        if (a != "-ui" && a != "--ui" && a != "--gui") {
            wxArgv.push_back(argv[i]);
        }
    }
    int wxArgc = static_cast<int>(wxArgv.size());

    // Enter wxWidgets event loop (blocks until GUI exits)
    wxApp::SetInstance(new UIApp(*appConfig, db));
    int ret = wxEntry(wxArgc, wxArgv.data());

    // Cleanup after GUI exits
    XrayManager::release();
    // The sqlite3 handle is owned by the AppController (it closes the current
    // handle and every handle a database switch replaced, see
    // AppController::~AppController). Closing it here would close an
    // already-closed handle after a database switch.
    Logger::close();

    // 主线程 thread_local 析构必须在静态析构之前停用，否则 wxWidgets 的
    // ~UntranslatedStringHolder 会去 lock 已被销毁的 wxCriticalSection
    // （Win7 关闭 validproxy 时 ntdll 0xC0000005）。见 platform/ExitTlsGuard.h。
    platform::suppressMainThreadTlsDtorsAtProcessExit();

    return ret;
}

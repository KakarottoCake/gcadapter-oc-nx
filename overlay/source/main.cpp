// gcadapter-oc-nx overlay (Tesla / Ultrahand)
//
// A thin front-end for the sys-gcoc sysmodule. It does not touch `usb` itself -
// it has no debug rights and no business doing so. It reads the sysmodule's
// status file, lets the user toggle the feature and pick a polling rate, and
// signals the sysmodule to re-apply by writing config.ini plus an `apply`
// trigger file. Deliberately no custom IPC: the file channel is robust and
// needs no matching server code.

#define TESLA_INIT_IMPL
#include <tesla.hpp>

#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>

#include "gcoc_patch.h"

namespace {

constexpr const char *kConfigDir   = "/config/sys-gcoc";
constexpr const char *kConfigPath  = "/config/sys-gcoc/config.ini";
constexpr const char *kStatusPath  = "/config/sys-gcoc/status.ini";
constexpr const char *kApplyPath   = "/config/sys-gcoc/apply";
constexpr const char *kVerifyPath  = "/config/sys-gcoc/verify";

constexpr u32 kRates[] = {1000, 500, 250, 125};

// ---- tiny ini helpers (self-contained; the overlay owns only these files) ---

std::string readValue(const char *path, const char *key, const char *fallback) {
    FILE *f = fopen(path, "r");
    if (!f) return fallback;

    std::string result = fallback;
    char line[256];
    const size_t klen = strlen(key);
    while (fgets(line, sizeof(line), f)) {
        // Skip comments/sections.
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';' || *p == '[') continue;

        if (strncmp(p, key, klen) == 0) {
            char *eq = strchr(p, '=');
            if (!eq) continue;
            char *v = eq + 1;
            while (*v == ' ' || *v == '\t') v++;
            char *end = v + strlen(v);
            while (end > v && (end[-1] == '\n' || end[-1] == '\r' ||
                               end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
            result = v;
            break;
        }
    }
    fclose(f);
    return result;
}

int readInt(const char *path, const char *key, int fallback) {
    std::string v = readValue(path, key, "");
    if (v.empty()) return fallback;
    return atoi(v.c_str());
}

struct Settings {
    bool enabled = false;
    u32  rate = 500;
};

Settings loadSettings() {
    Settings s;
    s.enabled = readInt(kConfigPath, "enabled", 0) != 0;
    u32 r = static_cast<u32>(readInt(kConfigPath, "rate", 500));
    s.rate = (gcoc_interval_for_hz(r) != 0) ? r : 500;
    return s;
}

void saveSettings(const Settings &s) {
    mkdir("/config", 0777);
    mkdir(kConfigDir, 0777);
    FILE *f = fopen(kConfigPath, "w");
    if (!f) return;
    fprintf(f,
        "; gcadapter-oc-nx configuration (written by overlay)\n"
        "; rate: 1000 | 500 | 250 | 125\n"
        "[general]\n"
        "enabled=%d\n"
        "rate=%u\n"
        "apply_on_boot=%d\n"
        "logging=%d\n",
        s.enabled ? 1 : 0, s.rate,
        readInt(kConfigPath, "apply_on_boot", 1),
        readInt(kConfigPath, "logging", 0));
    fclose(f);
}

// Ask the sysmodule to re-read config and re-apply.
void triggerApply() {
    mkdir("/config", 0777);
    mkdir(kConfigDir, 0777);
    FILE *f = fopen(kApplyPath, "w");
    if (f) { fputc('1', f); fclose(f); }
}

void triggerVerify() {
    mkdir("/config", 0777);
    mkdir(kConfigDir, 0777);
    FILE *f = fopen(kVerifyPath, "w");
    if (f) { fputc('1', f); fclose(f); }
}

std::string rateLabel(u32 hz) {
    return std::to_string(hz) + " Hz";
}

} // namespace

class GcocGui : public tsl::Gui {
public:
    GcocGui() { m_settings = loadSettings(); }

    tsl::elm::Element *createUI() override {
        auto *frame = new tsl::elm::OverlayFrame("GC Adapter OC", "gcadapter-oc-nx  v0.1.7-alpha");
        auto *list = new tsl::elm::List();

        // ---- status (read from the sysmodule) -------------------------------
        list->addItem(new tsl::elm::CategoryHeader("Status"));

        std::string state   = readValue(kStatusPath, "state", "sysmodule not running");
        int present         = readInt(kStatusPath, "adapter_present", -1);
        u32  activeRate     = static_cast<u32>(readInt(kStatusPath, "active_rate", 0));
        std::string endpointState = readValue(kStatusPath, "endpoint_state", "not verified");
        u32 endpointRate = static_cast<u32>(readInt(kStatusPath, "endpoint_rate", 0));

        m_stateItem = new tsl::elm::ListItem("Patch");
        m_stateItem->setValue(state, isBadState(state));
        list->addItem(m_stateItem);

        m_adapterItem = new tsl::elm::ListItem("Adapter ownership");
        m_adapterItem->setValue(present < 0 ? "left to Horizon" :
                                (present ? "connected" : "not detected"), present == 0);
        list->addItem(m_adapterItem);

        m_activeItem = new tsl::elm::ListItem("Patch target");
        m_activeItem->setValue(activeRate ? rateLabel(activeRate) : "-");
        list->addItem(m_activeItem);

        m_endpointItem = new tsl::elm::ListItem("Endpoint context");
        m_endpointItem->setValue(endpointRate ? rateLabel(endpointRate) : endpointState,
                                 endpointState.find("target programmed") == std::string::npos);
        list->addItem(m_endpointItem);

        // ---- settings -------------------------------------------------------
        list->addItem(new tsl::elm::CategoryHeader("Settings"));

        auto *toggle = new tsl::elm::ToggleListItem("Enabled", m_settings.enabled);
        toggle->setStateChangedListener([this](bool state) {
            m_settings.enabled = state;
            saveSettings(m_settings);
            triggerApply();
        });
        list->addItem(toggle);

        m_rateItem = new tsl::elm::ListItem("Polling rate");
        m_rateItem->setValue(rateLabel(m_settings.rate));
        m_rateItem->setClickListener([this](u64 keys) {
            if (keys & HidNpadButton_A) { cycleRate(+1); return true; }
            if (keys & HidNpadButton_Y) { cycleRate(-1); return true; }
            return false;
        });
        list->addItem(m_rateItem);

        auto *reapply = new tsl::elm::ListItem("Re-apply now");
        reapply->setClickListener([this](u64 keys) {
            if (keys & HidNpadButton_A) {
                triggerApply();
                if (m_stateItem) m_stateItem->setValue("applying...", false);
                return true;
            }
            return false;
        });
        list->addItem(reapply);

        auto *verify = new tsl::elm::ListItem("Verify after replug");
        verify->setClickListener([this](u64 keys) {
            if (keys & HidNpadButton_A) {
                triggerVerify();
                if (m_endpointItem) m_endpointItem->setValue("scanning...", false);
                return true;
            }
            return false;
        });
        list->addItem(verify);

        // ---- help -----------------------------------------------------------
        list->addItem(new tsl::elm::CategoryHeader("Notes"));
        auto *note1 = new tsl::elm::ListItem("Rate change");
        note1->setValue("replug adapter", true);
        list->addItem(note1);

        frame->setContent(list);
        return frame;
    }

    // Refresh the status lines periodically while the overlay is open.
    void update() override {
        if (!m_stateItem) return;
        std::string state = readValue(kStatusPath, "state", "sysmodule not running");
        m_stateItem->setValue(state, isBadState(state));

        int present = readInt(kStatusPath, "adapter_present", -1);
        if (m_adapterItem)
            m_adapterItem->setValue(present < 0 ? "left to Horizon" :
                                    (present ? "connected" : "not detected"), present == 0);

        u32 activeRate = static_cast<u32>(readInt(kStatusPath, "active_rate", 0));
        if (m_activeItem)
            m_activeItem->setValue(activeRate ? rateLabel(activeRate) : "-");

        std::string endpointState = readValue(kStatusPath, "endpoint_state", "not verified");
        u32 endpointRate = static_cast<u32>(readInt(kStatusPath, "endpoint_rate", 0));
        if (m_endpointItem)
            m_endpointItem->setValue(endpointRate ? rateLabel(endpointRate) : endpointState,
                                     endpointState.find("target programmed") == std::string::npos);
    }

private:
    static bool isBadState(const std::string &s) {
        // Anything that isn't a clean "applied"/"stock" reads as a problem.
        return s.find("applied") == std::string::npos &&
               s.find("stock") == std::string::npos;
    }

    void cycleRate(int dir) {
        const int n = static_cast<int>(sizeof(kRates) / sizeof(kRates[0]));
        int idx = 0;
        for (int i = 0; i < n; i++) if (kRates[i] == m_settings.rate) { idx = i; break; }
        idx = (idx + dir + n) % n;
        m_settings.rate = kRates[idx];
        if (m_rateItem) m_rateItem->setValue(rateLabel(m_settings.rate));
        saveSettings(m_settings);
        triggerApply();
    }

    Settings m_settings;
    tsl::elm::ListItem *m_stateItem   = nullptr;
    tsl::elm::ListItem *m_adapterItem = nullptr;
    tsl::elm::ListItem *m_activeItem  = nullptr;
    tsl::elm::ListItem *m_endpointItem = nullptr;
    tsl::elm::ListItem *m_rateItem    = nullptr;
};

class GcocOverlay : public tsl::Overlay {
public:
    // libtesla does NOT keep the SD mounted (see hlp::doWithSDCardHandle, which
    // mounts only for the duration of a call). Without a mounted filesystem there
    // is no default devoptab device, so any fopen()/mkdir() on /config dereferences
    // an invalid device pointer and the overlay crashes (fatal 2168-0002). Mount it
    // once for the whole overlay lifetime; fsInitialize() already ran in __appInit,
    // and this runs before the GUI (and its file I/O) is constructed.
    void initServices() override { fsdevMountSdmc(); }
    void exitServices() override { fsdevUnmountDevice("sdmc"); }

    std::unique_ptr<tsl::Gui> loadInitialGui() override {
        return initially<GcocGui>();
    }
};

int main(int argc, char **argv) {
    return tsl::loop<GcocOverlay>(argc, argv);
}

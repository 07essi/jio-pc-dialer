#include <pjsua2.hpp>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace pj;

static std::atomic<bool> g_running{true};
static bool g_debug = false;
static bool g_events = false;

static void emit_event(const std::string& line) {
    if (!g_events) return;
    std::cout << "\n[EVT] " << line << std::endl;
}

static void print_prompt() {
    if (!g_events) {
        std::cout << "> " << std::flush;
    }
}

static void handle_sig(int) {
    g_running = false;
}

static std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

static std::string sanitize_display_name(const std::string& raw) {
    std::string out;
    for (char c : raw) {
        if (c != '"' && c != '\r' && c != '\n' && c != '<' && c != '>' && c != '\\') {
            out.push_back(c);
        }
    }
    size_t start = out.find_first_not_of(" \t");
    if (start == std::string::npos) return "";
    size_t end = out.find_last_not_of(" \t");
    return out.substr(start, end - start + 1);
}

static std::string get_local_ip_for_target(const std::string& target_ip) {
    int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return "";
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(5068);
    if (::inet_pton(AF_INET, target_ip.c_str(), &addr.sin_addr) != 1) {
        ::close(sock);
        return "";
    }
    if (::connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        sockaddr_in local{};
        socklen_t len = sizeof(local);
        if (::getsockname(sock, reinterpret_cast<sockaddr*>(&local), &len) == 0) {
            char buf[INET_ADDRSTRLEN]{};
            if (::inet_ntop(AF_INET, &local.sin_addr, buf, sizeof(buf))) {
                ::close(sock);
                return std::string(buf);
            }
        }
    }
    ::close(sock);
    return "";
}

static std::string format_destination_number(const std::string& raw, const std::string& local_msisdn) {
    std::string clean;
    for (char c : raw) {
        if (std::isdigit(static_cast<unsigned char>(c)) || c == '+' || c == '*' || c == '#') {
            clean.push_back(c);
        }
    }
    if (clean.empty()) return "";
    if (clean.rfind("+91", 0) == 0 && clean.size() > 3) {
        clean = clean.substr(3);
    } else if (clean[0] == '+') {
        clean = clean.substr(1);
    }
    if (clean.size() == 10 && clean[0] != '0') {
        clean = "0" + clean;
    } else if (clean.size() == 8 && clean[0] >= '2' && clean[0] <= '9') {
        std::string digits;
        for (char c : local_msisdn) {
            if (std::isdigit(static_cast<unsigned char>(c))) digits.push_back(c);
        }
        if (digits.size() == 12 && digits.rfind("91", 0) == 0) {
            digits = "0" + digits.substr(2);
        }
        if (digits.size() == 11 && digits[0] == '0') {
            clean = digits.substr(0, 3) + clean;
        }
    } else if (clean.size() == 12 && clean.rfind("91", 0) == 0 && clean[2] >= '6' && clean[2] <= '9') {
        clean = "0" + clean.substr(2);
    }
    return clean;
}

struct AccountSettings {
    std::string username;
    std::string auth_user;
    std::string password;
    std::string sip_domain;
    std::string proxy_host;
    int proxy_port = 5068;
    std::string id_uri;
    std::string msisdn;
    std::string instance_uuid;
    std::string display_name;
    bool hide_caller_id = false;
    std::string config_file;
};

static std::string trim_ws(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static void save_dialer_config(const AccountSettings& cfg) {
    if (cfg.config_file.empty()) return;
    std::ofstream out(cfg.config_file, std::ios::trunc);
    if (!out) return;
    out << "display_name=" << sanitize_display_name(cfg.display_name) << "\n";
    out << "hide_caller_id=" << (cfg.hide_caller_id ? "1" : "0") << "\n";
}

static bool is_anonymous_token(const std::string& val) {
    std::string low = to_lower(trim_ws(val));
    return low.empty() || low == "anonymous" || low == "unavailable" ||
           low == "unknown" || low == "restricted" || low == "private";
}

static void parse_sip_name_addr(const std::string& raw, std::string& out_name, std::string& out_num) {
    out_name.clear();
    out_num.clear();
    std::string v = trim_ws(raw);
    if (v.empty()) return;

    size_t lt = v.find('<');
    size_t gt = (lt != std::string::npos) ? v.find('>', lt) : std::string::npos;
    std::string uri_part;
    if (lt != std::string::npos && gt != std::string::npos && gt > lt) {
        std::string prefix = trim_ws(v.substr(0, lt));
        if (!prefix.empty()) {
            out_name = sanitize_display_name(prefix);
        }
        uri_part = trim_ws(v.substr(lt + 1, gt - lt - 1));
    } else {
        size_t semi = v.find(';');
        uri_part = trim_ws((semi != std::string::npos) ? v.substr(0, semi) : v);
    }

    std::string low_uri = to_lower(uri_part);
    if (low_uri.rfind("sip:", 0) == 0 || low_uri.rfind("tel:", 0) == 0) {
        uri_part = uri_part.substr(4);
    } else if (low_uri.rfind("sips:", 0) == 0) {
        uri_part = uri_part.substr(5);
    }
    size_t semi = uri_part.find(';');
    if (semi != std::string::npos) uri_part = uri_part.substr(0, semi);
    size_t at = uri_part.find('@');
    if (at != std::string::npos) uri_part = uri_part.substr(0, at);
    out_num = trim_ws(uri_part);
}

static std::vector<std::string> get_sip_headers(const std::string& whole_msg, const std::string& target_name_lower) {
    std::vector<std::string> vals;
    std::istringstream iss(whole_msg);
    std::string line;
    std::string current_name;
    std::string current_val;
    auto flush_cur = [&]() {
        if (!current_name.empty() && current_name == target_name_lower) {
            vals.push_back(trim_ws(current_val));
        }
        current_name.clear();
        current_val.clear();
    };
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) break; // End of SIP headers
        if (line[0] == ' ' || line[0] == '\t') {
            if (!current_name.empty()) {
                current_val += " " + trim_ws(line);
            }
            continue;
        }
        flush_cur();
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            current_name = to_lower(trim_ws(line.substr(0, colon)));
            current_val = trim_ws(line.substr(colon + 1));
        }
    }
    flush_cur();
    return vals;
}

static std::string extract_caller_id_from_sip(const std::string& whole_msg, const std::string& fallback_uri) {
    std::string best_name;
    std::string best_num;
    auto consider_list = [&](const std::vector<std::string>& hdrs) {
        for (const auto& h : hdrs) {
            std::string name, num;
            parse_sip_name_addr(h, name, num);
            if (!is_anonymous_token(name) && best_name.empty()) {
                best_name = name;
            }
            if (!is_anonymous_token(num) && best_num.empty()) {
                best_num = num;
            }
        }
    };

    if (!whole_msg.empty()) {
        consider_list(get_sip_headers(whole_msg, "p-asserted-identity"));
        consider_list(get_sip_headers(whole_msg, "remote-party-id"));
        consider_list(get_sip_headers(whole_msg, "from"));
    }
    if ((best_name.empty() || best_num.empty()) && !fallback_uri.empty()) {
        std::string name, num;
        parse_sip_name_addr(fallback_uri, name, num);
        if (!is_anonymous_token(name) && best_name.empty()) best_name = name;
        if (!is_anonymous_token(num) && best_num.empty()) best_num = num;
    }

    if (best_name.empty() && best_num.empty()) {
        if (!whole_msg.empty()) {
            for (const auto& priv : get_sip_headers(whole_msg, "privacy")) {
                std::string low = to_lower(priv);
                if (low.find("id") != std::string::npos ||
                    low.find("user") != std::string::npos ||
                    low.find("header") != std::string::npos) {
                    return "Private / Anonymous";
                }
            }
        }
        return fallback_uri.empty() ? "Unknown" : fallback_uri;
    }

    if (!best_name.empty() && !best_num.empty() && to_lower(best_name) != to_lower(best_num)) {
        return best_name + " (" + best_num + ")";
    }
    return !best_num.empty() ? best_num : best_name;
}

static std::string extract_rx_msg_from_event(const SipEvent& ev) {
    if (ev.type == PJSIP_EVENT_TSX_STATE && ev.body.tsxState.type == PJSIP_EVENT_RX_MSG) {
        return ev.body.tsxState.src.rdata.wholeMsg;
    } else if (ev.type == PJSIP_EVENT_RX_MSG) {
        return ev.body.rxMsg.rdata.wholeMsg;
    }
    return "";
}

class JioCall;

class AudioWatchdogPort : public AudioMediaPort {
public:
    std::atomic<uint64_t> rx_frames{0};
    std::atomic<uint64_t> tx_frames{0};

    void onFrameRequested(MediaFrame& frame) override {
        tx_frames.fetch_add(1, std::memory_order_relaxed);
        frame.type = PJMEDIA_FRAME_TYPE_AUDIO;
        frame.buf.assign(frame.size, 0);
    }

    void onFrameReceived(MediaFrame&) override {
        rx_frames.fetch_add(1, std::memory_order_relaxed);
    }
};

class JioDialerApp {
public:
    Endpoint ep;
    std::mutex mtx;
    std::shared_ptr<Account> acc;
    std::shared_ptr<JioCall> active_call;
    AccountSettings cfg;
    bool registered = false;
    int last_reg_code = 0;
    std::string last_reg_reason;

    std::unique_ptr<AudioWatchdogPort> watchdog_port;
    std::atomic<bool> audio_active{false};
    std::atomic<bool> watchdog_stop{false};
    std::atomic<uint64_t> audio_epoch{0};
    std::mutex watchdog_mtx;
    std::condition_variable watchdog_cv;
    std::thread watchdog_thread;

    void init_watchdog();
    void destroy_watchdog();
    void start_watchdog();
    void stop_watchdog();
    void ensure_watchdog_connected(bool enable);
    void reopen_audio_device();
    void select_audio_devices();
    void refresh_audio_devices();
    void configure_codecs();
    void register_account();
    void make_call(const std::string& number, bool raw = false);
    void answer_call();
    void hangup_call();
    std::atomic<bool> muted{false};
    void set_muted(bool m);
    void send_dtmf(const std::string& digits);
    void on_call_ended(JioCall* call);
};

static void print_sip_error_from_event(const SipEvent& ev) {
    std::string msg = extract_rx_msg_from_event(ev);
    if (!msg.empty() && (msg.rfind("SIP/2.0 4", 0) == 0 ||
                         msg.rfind("SIP/2.0 5", 0) == 0 ||
                         msg.rfind("SIP/2.0 6", 0) == 0)) {
        std::string first_line = msg;
        size_t nl = first_line.find_first_of("\r\n");
        if (nl != std::string::npos) first_line = first_line.substr(0, nl);
        emit_event("SIP_ERR " + first_line);
        std::cout << "\n[SIP ERR RESPONSE]\n" << msg << "\n> " << std::flush;
    }
}

class JioCall : public Call {
public:
    JioDialerApp& app;
    std::string caller_display;

    JioCall(Account& account, JioDialerApp& a, int call_id = PJSUA_INVALID_ID)
        : Call(account, call_id), app(a) {}

    void update_caller_id_from_event(const SipEvent& ev, const std::string& fallback_uri) {
        std::string msg = extract_rx_msg_from_event(ev);
        if (msg.empty()) return;
        std::string parsed = extract_caller_id_from_sip(msg, "");
        if (!parsed.empty() && parsed != "Unknown") {
            caller_display = parsed;
        } else if (caller_display.empty() && !fallback_uri.empty()) {
            caller_display = extract_caller_id_from_sip("", fallback_uri);
        }
    }

    void connect_media() {
        try {
            CallInfo ci = getInfo();
            AudDevManager& adm = app.ep.audDevManager();
            for (unsigned i = 0; i < ci.media.size(); ++i) {
                if (ci.media[i].type == PJMEDIA_TYPE_AUDIO &&
                    ci.media[i].status == PJSUA_CALL_MEDIA_ACTIVE) {
                    app.ensure_watchdog_connected(true);
                    AudioMedia aud = getAudioMedia(static_cast<int>(i));
                    aud.startTransmit(adm.getPlaybackDevMedia());
                    if (app.muted.load()) {
                        adm.getCaptureDevMedia().stopTransmit(aud);
                    } else {
                        adm.getCaptureDevMedia().startTransmit(aud);
                    }
                    emit_event("AUDIO Connected port=" + std::to_string(aud.getPortId()));
                    std::cout << "\n[AUDIO] Connected PC mic & speaker (port="
                              << aud.getPortId() << ")!\n> " << std::flush;
                }
            }
        } catch (Error& e) {
            std::cerr << "\n[AUDIO] Media connect error: " << e.info() << "\n> " << std::flush;
        }
    }

    void onCallState(OnCallStateParam& prm) override {
        try {
            print_sip_error_from_event(prm.e);
            CallInfo ci = getInfo();
            update_caller_id_from_event(prm.e, ci.remoteUri);
            std::string label = caller_display.empty()
                                    ? extract_caller_id_from_sip("", ci.remoteUri)
                                    : caller_display;
            emit_event("CALL " + ci.stateText + "|" + label + "|" + ci.remoteUri + "|" +
                       std::to_string(ci.lastStatusCode) + "|" + ci.lastReason);
            std::cout << "\n[CALL] state=" << ci.stateText
                      << " caller=" << label
                      << " remote=" << ci.remoteUri
                      << " code=" << ci.lastStatusCode
                      << " (" << ci.lastReason << ")\n> " << std::flush;
            if (ci.state == PJSIP_INV_STATE_EARLY || ci.state == PJSIP_INV_STATE_CONFIRMED) {
                connect_media();
            } else if (ci.state == PJSIP_INV_STATE_DISCONNECTED) {
                app.on_call_ended(this);
            }
        } catch (Error& e) {
            std::cerr << "\n[CALL] onCallState err: " << e.info() << "\n> " << std::flush;
        }
    }

    void onCallTsxState(OnCallTsxStateParam& prm) override {
        try {
            print_sip_error_from_event(prm.e);
            std::string msg = extract_rx_msg_from_event(prm.e);
            if (!msg.empty()) {
                std::string parsed = extract_caller_id_from_sip(msg, "");
                if (!parsed.empty() && parsed != "Unknown") {
                    caller_display = parsed;
                }
            }
        } catch (...) {}
    }

    void onCallMediaState(OnCallMediaStateParam&) override {
        connect_media();
    }
};

class JioAccount : public Account {
public:
    JioDialerApp& app;
    explicit JioAccount(JioDialerApp& a) : app(a) {}

    void onRegState(OnRegStateParam& prm) override {
        app.last_reg_code = prm.code;
        app.last_reg_reason = prm.reason;
        app.registered = (prm.code == PJSIP_SC_OK && prm.expiration > 0);
        emit_event("REG " + std::string(app.registered ? "1" : "0") + " " +
                   std::to_string(prm.code) + " " + prm.reason);
        std::cout << "\n[REG] " << (app.registered ? "REGISTERED" : "NOT_REGISTERED")
                  << " code=" << prm.code << " (" << prm.reason << ")"
                  << " exp=" << prm.expiration << "\n> " << std::flush;
    }

    void onIncomingCall(OnIncomingCallParam& prm) override {
        try {
            std::shared_ptr<JioCall> call;
            {
                std::lock_guard<std::mutex> lock(app.mtx);
                if (app.active_call) {
                    auto busy = std::make_unique<JioCall>(*this, app, prm.callId);
                    CallOpParam op;
                    op.statusCode = PJSIP_SC_BUSY_HERE;
                    busy->answer(op);
                    return;
                }
                call = std::make_shared<JioCall>(*this, app, prm.callId);
                app.active_call = call;
            }
            CallInfo ci = call->getInfo();
            call->caller_display = extract_caller_id_from_sip(prm.rdata.wholeMsg, ci.remoteUri);
            CallOpParam ring;
            ring.statusCode = PJSIP_SC_RINGING;
            call->answer(ring);
            app.ensure_watchdog_connected(true);
            emit_event("INCOMING " + call->caller_display + "|" + ci.remoteUri);
            std::cout << "\n[INCOMING CALL] Caller: " << call->caller_display
                      << " (raw: " << ci.remoteUri << ")"
                      << "\nType 'answer' to pick up or 'hangup' to reject.\n> " << std::flush;
        } catch (Error& e) {
            std::cerr << "\n[INCOMING] Error: " << e.info() << "\n> " << std::flush;
        }
    }
};

void JioDialerApp::init_watchdog() {
    if (watchdog_port) return;
    auto port = std::make_unique<AudioWatchdogPort>();
    MediaFormatAudio fmt;
    fmt.init(PJMEDIA_FORMAT_L16, 8000, 1, 20000, 16);
    port->createPort("audio_watchdog", fmt);
    watchdog_port = std::move(port);
}

void JioDialerApp::destroy_watchdog() {
    if (!watchdog_port) return;
    try {
        ensure_watchdog_connected(false);
    } catch (...) {}
    watchdog_port.reset();
}

void JioDialerApp::ensure_watchdog_connected(bool enable) {
    if (!watchdog_port) return;
    try {
        AudDevManager& adm = ep.audDevManager();
        if (enable) {
            adm.getCaptureDevMedia().startTransmit(*watchdog_port);
            watchdog_port->startTransmit(adm.getPlaybackDevMedia());
            if (!audio_active.exchange(true)) {
                audio_epoch.fetch_add(1);
                watchdog_cv.notify_all();
            }
        } else {
            audio_active.store(false);
            adm.getCaptureDevMedia().stopTransmit(*watchdog_port);
            watchdog_port->stopTransmit(adm.getPlaybackDevMedia());
        }
    } catch (Error&) {
    }
}

void JioDialerApp::reopen_audio_device() {
    try {
        ep.audDevManager().setNullDev();
    } catch (Error& e) {
        std::cerr << "[AUDIO] setNullDev warning: " << e.info() << "\n";
    }

    {
        std::unique_lock<std::mutex> wlock(watchdog_mtx);
        watchdog_cv.wait_for(wlock, std::chrono::milliseconds(200),
                             [this]() { return watchdog_stop.load() || !g_running.load(); });
    }
    if (watchdog_stop.load() || !g_running.load()) return;

    std::shared_ptr<JioCall> call;
    {
        std::lock_guard<std::mutex> lock(mtx);
        call = active_call;
    }
    if (!call) {
        ensure_watchdog_connected(false);
        return;
    }

    select_audio_devices();
    ensure_watchdog_connected(true);
    try {
        if (call->isActive()) {
            call->connect_media();
        }
    } catch (Error& e) {
        std::cerr << "[AUDIO] Reconnect warning: " << e.info() << "\n";
    }
}

void JioDialerApp::start_watchdog() {
    watchdog_stop.store(false);
    watchdog_thread = std::thread([this]() {
        try {
            ep.libRegisterThread("audio_watchdog");
        } catch (Error&) {}

        uint64_t prev_rx = watchdog_port ? watchdog_port->rx_frames.load(std::memory_order_relaxed) : 0;
        uint64_t prev_tx = watchdog_port ? watchdog_port->tx_frames.load(std::memory_order_relaxed) : 0;
        uint64_t seen_epoch = audio_epoch.load();
        int stall_ticks = 0;
        int recoveries = 0;

        while (!watchdog_stop.load() && g_running.load()) {
            {
                std::unique_lock<std::mutex> wlock(watchdog_mtx);
                watchdog_cv.wait_for(wlock, std::chrono::milliseconds(250),
                                     [this]() { return watchdog_stop.load() || !g_running.load(); });
            }
            if (watchdog_stop.load() || !g_running.load()) break;

            uint64_t cur_epoch = audio_epoch.load();
            if (cur_epoch != seen_epoch) {
                seen_epoch = cur_epoch;
                prev_rx = watchdog_port ? watchdog_port->rx_frames.load(std::memory_order_relaxed) : 0;
                prev_tx = watchdog_port ? watchdog_port->tx_frames.load(std::memory_order_relaxed) : 0;
                stall_ticks = 0;
                recoveries = 0;
            }

            if (!audio_active.load() || !watchdog_port) {
                stall_ticks = 0;
                continue;
            }

            uint64_t cur_rx = watchdog_port->rx_frames.load(std::memory_order_relaxed);
            uint64_t cur_tx = watchdog_port->tx_frames.load(std::memory_order_relaxed);
            if (cur_rx != prev_rx && cur_tx != prev_tx) {
                prev_rx = cur_rx;
                prev_tx = cur_tx;
                stall_ticks = 0;
            } else {
                stall_ticks++;
                if (stall_ticks >= 3 && recoveries < 3) {
                    std::cout << "\n[AUDIO] Audio stream stalled (PipeWire/Bluetooth profile switch), reopening sound device...\n> "
                              << std::flush;
                    reopen_audio_device();
                    prev_rx = watchdog_port->rx_frames.load(std::memory_order_relaxed);
                    prev_tx = watchdog_port->tx_frames.load(std::memory_order_relaxed);
                    stall_ticks = 0;
                    recoveries++;
                }
            }
        }
    });
}

void JioDialerApp::stop_watchdog() {
    watchdog_stop.store(true);
    watchdog_cv.notify_all();
    if (watchdog_thread.joinable()) {
        watchdog_thread.join();
    }
}

void JioDialerApp::on_call_ended(JioCall* call) {
    {
        std::lock_guard<std::mutex> lock(mtx);
        if (active_call.get() == call) {
            active_call.reset();
        } else {
            return;
        }
    }
    muted.store(false);
    ensure_watchdog_connected(false);
}

void JioDialerApp::select_audio_devices() {
    try {
        AudDevManager& adm = ep.audDevManager();
        AudioDevInfoVector2 devs = adm.enumDev2();
        int best_cap = -1, best_play = -1;
        int fallback_cap = -1, fallback_play = -1;
        for (int i = 0; i < static_cast<int>(devs.size()); ++i) {
            std::string name = to_lower(devs[i].name);
            bool is_virtual = (name == "pulse" || name == "pipewire" || name == "default");
            if (devs[i].inputCount > 0) {
                if (fallback_cap < 0) fallback_cap = i;
                if (name == "pulse" || name == "pipewire") best_cap = i;
                else if (best_cap < 0 && is_virtual) best_cap = i;
            }
            if (devs[i].outputCount > 0) {
                if (fallback_play < 0) fallback_play = i;
                if (name == "pulse" || name == "pipewire") best_play = i;
                else if (best_play < 0 && is_virtual) best_play = i;
            }
        }
        if (best_cap >= 0) adm.setCaptureDev(best_cap);
        else if (fallback_cap >= 0) adm.setCaptureDev(fallback_cap);
        if (best_play >= 0) adm.setPlaybackDev(best_play);
        else if (fallback_play >= 0) adm.setPlaybackDev(fallback_play);
        int cap_id = adm.getCaptureDev();
        int play_id = adm.getPlaybackDev();
        std::string cap_name = (cap_id >= 0 && cap_id < static_cast<int>(devs.size())) ? devs[cap_id].name : "?";
        std::string play_name = (play_id >= 0 && play_id < static_cast<int>(devs.size())) ? devs[play_id].name : "?";
        emit_event("AUDIO Capture=" + cap_name + " Playback=" + play_name);
        std::cout << "[AUDIO] Capture dev=" << cap_id << " (" << cap_name
                  << ") Playback dev=" << play_id << " (" << play_name << ")\n";
    } catch (Error& e) {
        std::cerr << "[AUDIO] Device selection warning: " << e.info() << "\n";
    }
}

void JioDialerApp::refresh_audio_devices() {
    bool has_call = false;
    {
        std::lock_guard<std::mutex> lock(mtx);
        has_call = (active_call != nullptr);
    }
    try {
        if (has_call) {
            ep.audDevManager().setNullDev();
        }
        ep.audDevManager().refreshDevs();
    } catch (Error& e) {
        std::cerr << "[AUDIO] refreshDevs warning: " << e.info() << "\n";
    }
    select_audio_devices();
    std::shared_ptr<JioCall> call;
    {
        std::lock_guard<std::mutex> lock(mtx);
        call = active_call;
    }
    if (call) {
        ensure_watchdog_connected(true);
        try {
            if (call->isActive()) {
                call->connect_media();
            }
        } catch (Error& e) {
            std::cerr << "[AUDIO] Reconnect warning: " << e.info() << "\n";
        }
    }
}

void JioDialerApp::configure_codecs() {
    try {
        CodecInfoVector2 codecs = ep.codecEnum2();
        for (const auto& c : codecs) {
            std::string id = to_lower(c.codecId);
            bool is_wb = id.find("amr-wb") != std::string::npos;
            bool is_nb = id.find("amr") != std::string::npos && !is_wb;
            if (is_nb) {
                ep.codecSetPriority(c.codecId, 255);
                CodecParam p = ep.codecGetParam(c.codecId);
                p.info.avgBps = 12200;
                p.info.maxBps = 12200;
                p.setting.vad = false;
                p.setting.cng = false;
                p.setting.plc = true;
                p.setting.encFmtp.clear();
                for (const auto& kv : std::vector<std::pair<std::string, std::string>>{
                         {"octet-align", "1"},
                         {"mode-change-capability", "2"},
                         {"max-red", "0"},
                         {"mode-set", "0,1,2,3,4,5,6,7"}}) {
                    CodecFmtp f;
                    f.name = kv.first;
                    f.val = kv.second;
                    p.setting.encFmtp.push_back(f);
                }
                p.setting.decFmtp.clear();
                for (const auto& kv : std::vector<std::pair<std::string, std::string>>{
                         {"octet-align", "1"},
                         {"mode-set", "0,1,2,3,4,5,6,7"}}) {
                    CodecFmtp f;
                    f.name = kv.first;
                    f.val = kv.second;
                    p.setting.decFmtp.push_back(f);
                }
                ep.codecSetParam(c.codecId, p);
            } else if (is_wb) {
                ep.codecSetPriority(c.codecId, 240);
                CodecParam p = ep.codecGetParam(c.codecId);
                p.info.avgBps = 23850;
                p.info.maxBps = 23850;
                p.setting.vad = false;
                p.setting.cng = false;
                p.setting.plc = true;
                p.setting.encFmtp.clear();
                p.setting.decFmtp.clear();
                CodecFmtp f;
                f.name = "octet-align";
                f.val = "1";
                p.setting.encFmtp.push_back(f);
                p.setting.decFmtp.push_back(f);
                ep.codecSetParam(c.codecId, p);
            } else if (id.find("pcma") != std::string::npos || id.find("pcmu") != std::string::npos) {
                ep.codecSetPriority(c.codecId, 50);
            } else {
                ep.codecSetPriority(c.codecId, 0);
            }
        }
    } catch (Error& e) {
        std::cerr << "[CODEC] Warning: " << e.info() << "\n";
    }
}

void JioDialerApp::register_account() {
    AccountSettings local_cfg;
    {
        std::lock_guard<std::mutex> lock(mtx);
        registered = false;
        acc.reset();
        local_cfg = cfg;
    }
    try {
        std::string bare_id = local_cfg.id_uri;
        if (!bare_id.empty() && bare_id.front() != '<') {
            bare_id = "<" + bare_id + ">";
        }
        std::string clean_name = sanitize_display_name(local_cfg.display_name);
        std::string id_uri = (!clean_name.empty() && !bare_id.empty())
                                 ? ("\"" + clean_name + "\" " + bare_id)
                                 : bare_id;

        AccountConfig accCfg;
        accCfg.idUri = id_uri;
        accCfg.regConfig.registrarUri = "sip:" + local_cfg.sip_domain + ";transport=tls";
        accCfg.regConfig.timeoutSec = 300;
        accCfg.regConfig.firstRetryIntervalSec = 5;
        accCfg.regConfig.retryIntervalSec = 30;
        accCfg.regConfig.registerOnAdd = true;

        SipHeader pani;
        pani.hName = "P-Access-Network-Info";
        pani.hValue = "IEEE-802.11";
        accCfg.regConfig.headers.push_back(pani);

        SipHeader ppi;
        ppi.hName = "P-Preferred-Identity";
        ppi.hValue = id_uri;
        accCfg.regConfig.headers.push_back(ppi);

        accCfg.sipConfig.contactParams =
            ";+u.jio.jfv;+g.3gpp.icsi-ref=\"urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel\";+g.gsma.rcs.telephony=\"none\";video";
        accCfg.callConfig.prackUse = PJSUA_100REL_OPTIONAL;
        accCfg.callConfig.timerUse = PJSUA_SIP_TIMER_OPTIONAL;
        accCfg.callConfig.timerMinSESec = 90;
        accCfg.callConfig.timerSessExpiresSec = 1800;

        std::string proxy_uri = "sip:" + local_cfg.proxy_host + ":" + std::to_string(local_cfg.proxy_port) + ";transport=tls;lr";
        accCfg.sipConfig.proxies.push_back(proxy_uri);

        AuthCredInfo cred("Digest", "*", local_cfg.auth_user, 0, local_cfg.password);
        accCfg.sipConfig.authCreds.push_back(cred);

        accCfg.natConfig.sipOutboundUse = 1;
        accCfg.natConfig.sipOutboundInstanceId = "<" + local_cfg.instance_uuid + ">";
        accCfg.natConfig.udpKaIntervalSec = 15;
        accCfg.natConfig.contactRewriteUse = 1;
        accCfg.natConfig.viaRewriteUse = 1;
        accCfg.natConfig.sdpNatRewriteUse = 0;
        accCfg.natConfig.mediaStunUse = PJSUA_STUN_USE_DISABLED;
        accCfg.natConfig.sipStunUse = PJSUA_STUN_USE_DISABLED;

        std::string local_ip = get_local_ip_for_target(local_cfg.proxy_host);
        if (!local_ip.empty()) {
            accCfg.mediaConfig.transportConfig.publicAddress = local_ip;
        }
        accCfg.mediaConfig.transportConfig.port = 52000;
        accCfg.mediaConfig.transportConfig.portRange = 200;
        accCfg.mediaConfig.streamKaEnabled = true;
        accCfg.mediaConfig.lockCodecEnabled = false;

        std::cout << "[SIP] Registering From=" << id_uri << " via " << proxy_uri
                  << " (local_ip=" << local_ip << ")\n";

        auto new_acc = std::make_shared<JioAccount>(*this);
        new_acc->create(accCfg, true);
        std::lock_guard<std::mutex> lock(mtx);
        acc = std::move(new_acc);
    } catch (Error& e) {
        std::cerr << "[SIP] Registration error: " << e.info() << "\n";
    }
}

static std::string build_dial_uri(const std::string& input, const AccountSettings& cfg, bool raw) {
    size_t s = input.find_first_not_of(" \t\r\n");
    if (s == std::string::npos) return "";
    size_t e = input.find_last_not_of(" \t\r\n");
    std::string trimmed = input.substr(s, e - s + 1);
    if (trimmed.rfind("sip:", 0) == 0 || trimmed.rfind("tel:", 0) == 0) {
        return "<" + trimmed + ">";
    }
    if (trimmed.front() == '<' && trimmed.back() == '>') {
        return trimmed;
    }
    std::string dest = raw ? trimmed : format_destination_number(trimmed, cfg.msisdn);
    if (dest.empty()) return "";
    if (dest.find('@') != std::string::npos) {
        return "<sip:" + dest + ">";
    }
    return "<sip:" + dest + "@" + cfg.sip_domain + ">";
}

void JioDialerApp::make_call(const std::string& number, bool raw) {
    std::shared_ptr<Account> local_acc;
    AccountSettings local_cfg;
    {
        std::lock_guard<std::mutex> lock(mtx);
        if (!acc || !registered) {
            std::cout << "[CALL] Not registered yet!\n";
            return;
        }
        if (active_call) {
            std::cout << "[CALL] Another call is already active.\n";
            return;
        }
        local_acc = acc;
        local_cfg = cfg;
    }

    std::string sip_uri = build_dial_uri(number, local_cfg, raw);
    if (sip_uri.empty()) {
        std::cout << "[CALL] Invalid number.\n";
        return;
    }
    std::string bare_id = local_cfg.id_uri;
    if (!bare_id.empty() && bare_id.front() != '<') {
        bare_id = "<" + bare_id + ">";
    }
    std::string clean_name = sanitize_display_name(local_cfg.display_name);
    std::string ppi_val = (!clean_name.empty() && !bare_id.empty() && !local_cfg.hide_caller_id)
                              ? ("\"" + clean_name + "\" " + bare_id)
                              : bare_id;

    for (int attempt = 0; attempt < 2; ++attempt) {
        std::shared_ptr<JioCall> call;
        try {
            call = std::make_shared<JioCall>(*local_acc, *this);
            call->caller_display = extract_caller_id_from_sip("", sip_uri);
            {
                std::lock_guard<std::mutex> lock(mtx);
                if (active_call) {
                    std::cout << "[CALL] Another call is already active.\n";
                    return;
                }
                active_call = call;
            }
            CallOpParam prm(true);
            prm.opt.audioCount = 1;
            prm.opt.videoCount = 0;
            prm.opt.textCount = 0;

            SipHeader pani;
            pani.hName = "P-Access-Network-Info";
            pani.hValue = "IEEE-802.11";
            prm.txOption.headers.push_back(pani);

            SipHeader ppi;
            ppi.hName = "P-Preferred-Identity";
            ppi.hValue = ppi_val;
            prm.txOption.headers.push_back(ppi);

            if (local_cfg.hide_caller_id) {
                if (!bare_id.empty()) {
                    prm.txOption.localUri = "\"Anonymous\" " + bare_id;
                }
                SipHeader priv;
                priv.hName = "Privacy";
                priv.hValue = "id";
                prm.txOption.headers.push_back(priv);
                std::cout << "[CALL] Dialing " << sip_uri
                          << " (Caller ID hidden: Anonymous + Privacy: id)...\n";
            } else {
                std::cout << "[CALL] Dialing " << sip_uri << "...\n";
            }
            ensure_watchdog_connected(true);
            call->makeCall(sip_uri, prm);
            return;
        } catch (Error& e) {
            {
                std::lock_guard<std::mutex> lock(mtx);
                if (active_call == call) {
                    active_call.reset();
                }
            }
            ensure_watchdog_connected(false);
            if (attempt == 0 && e.status == PJMEDIA_EAUD_SYSERR) {
                std::cerr << "[AUDIO] Sound device open failed (" << e.reason
                          << "), refreshing audio devices and retrying...\n";
                refresh_audio_devices();
                continue;
            }
            std::cerr << "[CALL] makeCall failed: " << e.info() << "\n";
            return;
        }
    }
}

void JioDialerApp::answer_call() {
    std::shared_ptr<JioCall> call;
    {
        std::lock_guard<std::mutex> lock(mtx);
        call = active_call;
    }
    if (!call) {
        std::cout << "[CALL] No incoming call.\n";
        return;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        try {
            CallOpParam prm;
            prm.opt.audioCount = 1;
            prm.opt.videoCount = 0;
            prm.opt.textCount = 0;
            prm.statusCode = PJSIP_SC_OK;
            call->answer(prm);
            return;
        } catch (Error& e) {
            if (attempt == 0 && e.status == PJMEDIA_EAUD_SYSERR) {
                std::cerr << "[AUDIO] Sound device open failed on answer, refreshing audio devices...\n";
                refresh_audio_devices();
                continue;
            }
            std::cerr << "[CALL] answer failed: " << e.info() << "\n";
            return;
        }
    }
}

void JioDialerApp::hangup_call() {
    std::shared_ptr<JioCall> call;
    {
        std::lock_guard<std::mutex> lock(mtx);
        call = active_call;
    }
    if (!call) {
        std::cout << "[CALL] No active call.\n";
        return;
    }
    try {
        CallOpParam prm;
        call->hangup(prm);
    } catch (Error& e) {
        std::cerr << "[CALL] hangup failed: " << e.info() << "\n";
        on_call_ended(call.get());
    }
}

void JioDialerApp::set_muted(bool m) {
    muted.store(m);
    std::shared_ptr<JioCall> call;
    {
        std::lock_guard<std::mutex> lock(mtx);
        call = active_call;
    }
    if (call) {
        try {
            CallInfo ci = call->getInfo();
            AudDevManager& adm = ep.audDevManager();
            for (unsigned i = 0; i < ci.media.size(); ++i) {
                if (ci.media[i].type == PJMEDIA_TYPE_AUDIO &&
                    ci.media[i].status == PJSUA_CALL_MEDIA_ACTIVE) {
                    AudioMedia aud = call->getAudioMedia(static_cast<int>(i));
                    if (m) adm.getCaptureDevMedia().stopTransmit(aud);
                    else adm.getCaptureDevMedia().startTransmit(aud);
                }
            }
        } catch (Error&) {}
    }
    emit_event(std::string("MUTE ") + (m ? "1" : "0"));
    std::cout << "[AUDIO] Mic " << (m ? "MUTED" : "UNMUTED") << "\n";
}

void JioDialerApp::send_dtmf(const std::string& digits) {
    std::shared_ptr<JioCall> call;
    {
        std::lock_guard<std::mutex> lock(mtx);
        call = active_call;
    }
    if (!call) {
        std::cout << "[DTMF] No active call.\n";
        return;
    }
    try {
        call->dialDtmf(digits);
    } catch (Error& e) {
        std::cerr << "[DTMF] send failed: " << e.info() << "\n";
    }
}

int main(int argc, char* argv[]) {
    std::signal(SIGINT, handle_sig);
    std::signal(SIGTERM, handle_sig);

    AccountSettings cfg;
    for (int i = 1; i < argc; ++i) {
        std::string k = argv[i];
        if (k == "--debug") {
            g_debug = true;
            continue;
        }
        if (k == "--events") {
            g_events = true;
            continue;
        }
        if (k == "--hide-id") {
            cfg.hide_caller_id = true;
            continue;
        }
        if (i + 1 >= argc) break;
        std::string v = argv[++i];
        if (k == "--username") cfg.username = v;
        else if (k == "--auth-user") cfg.auth_user = v;
        else if (k == "--password") cfg.password = v;
        else if (k == "--domain") cfg.sip_domain = v;
        else if (k == "--proxy-host") cfg.proxy_host = v;
        else if (k == "--proxy-port") cfg.proxy_port = std::stoi(v);
        else if (k == "--id-uri") cfg.id_uri = v;
        else if (k == "--msisdn") cfg.msisdn = v;
        else if (k == "--instance-uuid") cfg.instance_uuid = v;
        else if (k == "--display-name") cfg.display_name = v;
        else if (k == "--config-file") cfg.config_file = v;
    }

    if (cfg.auth_user.empty() || cfg.password.empty() || cfg.sip_domain.empty() || cfg.proxy_host.empty()) {
        std::cerr << "Missing required SIP arguments. Run via jio_dialer.py.\n";
        return 1;
    }

    JioDialerApp app;
    app.cfg = cfg;

    try {
        app.ep.libCreate();
        EpConfig epCfg;
        epCfg.logConfig.msgLogging = 1;
        epCfg.logConfig.level = 5;
        epCfg.logConfig.consoleLevel = g_debug ? 5 : 2;
        epCfg.logConfig.filename = "/tmp/jio_sip.log";
        epCfg.uaConfig.userAgent = "JUICEJFV-1.3.32";
        epCfg.uaConfig.natTypeInSdp = 0;
        epCfg.medConfig.sndAutoCloseTime = 1;
        epCfg.medConfig.ecTailLen = 0;
        epCfg.medConfig.clockRate = 8000;
        epCfg.medConfig.sndClockRate = 48000;
        epCfg.medConfig.sndUseSwClock = false;
        epCfg.medConfig.sndPlayLatency = 100;
        epCfg.medConfig.sndRecLatency = 100;
        epCfg.medConfig.jbInit = 40;
        epCfg.medConfig.jbMinPre = 20;
        epCfg.medConfig.jbMaxPre = 80;
        epCfg.medConfig.jbMax = 300;
        epCfg.medConfig.channelCount = 1;
        epCfg.medConfig.noVad = true;

        app.ep.libInit(epCfg);

        TransportConfig tlsCfg;
        tlsCfg.port = 0;
        tlsCfg.tlsConfig.verifyServer = false;
        tlsCfg.tlsConfig.verifyClient = false;
        app.ep.transportCreate(PJSIP_TRANSPORT_TLS, tlsCfg);

        app.ep.libStart();
        app.init_watchdog();
        app.start_watchdog();
        app.select_audio_devices();
        app.configure_codecs();
        app.register_account();
    } catch (Error& e) {
        std::cerr << "[FATAL] PJSIP init error: " << e.info() << "\n";
        return 1;
    }

    std::cout << "\nCommands:\n"
              << "  call <number>   - Dial a number (e.g. call 9876543210)\n"
              << "  rawcall <num>   - Dial exact number or sip:/tel: URI without formatting\n"
              << "  answer          - Answer incoming call\n"
              << "  hangup          - Hang up / reject call\n"
              << "  dtmf <digits>   - Send DTMF digits\n"
              << "  name [text]     - Set/clear & save SIP Display Name, then re-register\n"
              << "  hideid [on|off] - Toggle/save anonymous outgoing Caller ID (Privacy: id)\n"
              << "  audio           - Refresh & re-select audio devices\n"
              << "  status          - Show registration & Caller ID status\n"
              << "  quit            - Exit\n" << std::flush;
    print_prompt();

    std::string line;
    while (g_running && std::getline(std::cin, line)) {
        size_t pos = line.find_first_not_of(" \t");
        if (pos == std::string::npos) {
            print_prompt();
            continue;
        }
        line = line.substr(pos);
        if (line == "quit" || line == "q" || line == "exit") {
            break;
        } else if (line.rfind("call ", 0) == 0) {
            app.make_call(line.substr(5), false);
        } else if (line.rfind("rawcall ", 0) == 0) {
            app.make_call(line.substr(8), true);
        } else if (line == "answer" || line == "a") {
            app.answer_call();
        } else if (line == "hangup" || line == "h") {
            app.hangup_call();
        } else if (line.rfind("dtmf ", 0) == 0) {
            app.send_dtmf(line.substr(5));
        } else if (line == "mute") {
            app.set_muted(true);
        } else if (line == "unmute") {
            app.set_muted(false);
        } else if (line == "reregister") {
            app.register_account();
        } else if (line == "audio") {
            app.refresh_audio_devices();
        } else if (line == "name" || line.rfind("name ", 0) == 0) {
            {
                std::lock_guard<std::mutex> lock(app.mtx);
                app.cfg.display_name = (line.size() > 5) ? sanitize_display_name(line.substr(5)) : "";
                save_dialer_config(app.cfg);
            }
            app.register_account();
        } else if (line == "hideid" || line.rfind("hideid ", 0) == 0) {
            std::string arg = (line.size() > 7) ? to_lower(trim_ws(line.substr(7))) : "";
            bool new_val = false;
            {
                std::lock_guard<std::mutex> lock(app.mtx);
                if (arg == "on" || arg == "1" || arg == "true") new_val = true;
                else if (arg == "off" || arg == "0" || arg == "false") new_val = false;
                else new_val = !app.cfg.hide_caller_id;
                app.cfg.hide_caller_id = new_val;
                save_dialer_config(app.cfg);
            }
            std::cout << "[CALLER-ID] Hide outgoing Caller ID (Anonymous + Privacy: id): "
                      << (new_val ? "ON" : "OFF") << "\n";
        } else if (line == "status") {
            std::string disp;
            bool hide_id = false;
            {
                std::lock_guard<std::mutex> lock(app.mtx);
                disp = sanitize_display_name(app.cfg.display_name);
                hide_id = app.cfg.hide_caller_id;
            }
            std::cout << "[STATUS] registered=" << (app.registered ? "YES" : "NO")
                      << " code=" << app.last_reg_code << " (" << app.last_reg_reason << ")"
                      << " display_name=\"" << disp << "\""
                      << " hide_caller_id=" << (hide_id ? "ON" : "OFF") << "\n";
        } else {
            std::cout << "Unknown command.\n";
        }
        print_prompt();
    }

    g_running = false;
    app.stop_watchdog();
    {
        std::lock_guard<std::mutex> lock(app.mtx);
        app.active_call.reset();
        app.acc.reset();
    }
    app.destroy_watchdog();
    app.ep.libDestroy();
    return 0;
}

// CoopRescue.h : le canal de secours d'une partie en ligne, partagé par les trois mods (melonDS, mGBA, Azahar).
//
// Quand l'hôte ET l'invité perdent le relais en même temps, le relais oublie la salle : l'hôte en reprend une avec un
// autre code, que l'invité ne peut plus apprendre (sa boîte aux lettres a disparu aussi). L'hôte dépose alors son
// nouveau code sur le serveur du projet (fonction Edge « rendezvous », dev/launcher/supabase), sous la clé
// « code d'origine : secret de partie » ; le secret, tiré au hasard par l'hôte, passe par le relais aux invités au
// début. L'invité qui ne retrouve plus la salle interroge la fonction toutes les quelques secondes.
// Aucun compte, rien de personnel : un code de salon, sa clé, six heures de vie. Bloquant : à appeler d'un fil à part.
// Réseau : curl (macOS, Linux : lancé sans shell) ; WinHTTP chargé à la demande (Windows). POKECOOP_RESCUE_URL (labo)
// remplace l'adresse.
#pragma once
#include <cctype>
#include <cstdlib>
#include <random>
#include <string>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#endif

namespace CoopRescue {

inline std::string url() {
    const char* v = std::getenv("POKECOOP_RESCUE_URL");
    return v && *v ? v : "https://rhjhlfedjzfcrdyvvtgm.supabase.co/functions/v1/rendezvous";
}

inline std::string newSecret() {
    static const char hex[] = "0123456789abcdef";
    std::random_device rd;
    std::string s;
    for (int i = 0; i < 32; i++) {
        s += hex[rd() & 15];
    }
    return s;
}

inline bool codeOk(const std::string& c) {
    if (c.size() < 3 || c.size() > 12) {
        return false;
    }
    for (char ch : c) {
        if (!isalnum(static_cast<unsigned char>(ch))) {
            return false;
        }
    }
    return true;
}

inline bool secretOk(const std::string& s) {
    if (s.size() != 32) {
        return false;
    }
    for (char ch : s) {
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
            return false;
        }
    }
    return true;
}

inline std::string keyOf(const std::string& origin, const std::string& secret) {
    return origin + ":" + secret;
}

// POST a JSON body, rend the answer's body ("" when the network or the server fails).
inline std::string post(const std::string& body) {
    const std::string u = url();
#ifdef _WIN32
    // WinHTTP, loaded on demand (no import library to add to the builds).
    HMODULE lib = LoadLibraryA("winhttp.dll");
    if (!lib) {
        return std::string();
    }
    typedef void* H;
    typedef H(WINAPI * Open)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
    typedef H(WINAPI * Connect)(H, LPCWSTR, WORD, DWORD);
    typedef H(WINAPI * OpenReq)(H, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR*, DWORD);
    typedef BOOL(WINAPI * Send)(H, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
    typedef BOOL(WINAPI * Recv)(H, LPVOID);
    typedef BOOL(WINAPI * Read)(H, LPVOID, DWORD, LPDWORD);
    typedef BOOL(WINAPI * Close)(H);
    typedef BOOL(WINAPI * Timeouts)(H, int, int, int, int);
    auto open = reinterpret_cast<Open>(GetProcAddress(lib, "WinHttpOpen"));
    auto connect = reinterpret_cast<Connect>(GetProcAddress(lib, "WinHttpConnect"));
    auto openReq = reinterpret_cast<OpenReq>(GetProcAddress(lib, "WinHttpOpenRequest"));
    auto send = reinterpret_cast<Send>(GetProcAddress(lib, "WinHttpSendRequest"));
    auto recv = reinterpret_cast<Recv>(GetProcAddress(lib, "WinHttpReceiveResponse"));
    auto read = reinterpret_cast<Read>(GetProcAddress(lib, "WinHttpReadData"));
    auto close = reinterpret_cast<Close>(GetProcAddress(lib, "WinHttpCloseHandle"));
    auto timeouts = reinterpret_cast<Timeouts>(GetProcAddress(lib, "WinHttpSetTimeouts"));
    std::string out;
    if (open && connect && openReq && send && recv && read && close) {
        // https://host/path
        const size_t hs = u.find("://");
        const size_t he = u.find('/', hs + 3);
        const std::string host = u.substr(hs + 3, he - hs - 3), path = u.substr(he);
        const bool tls = u.compare(0, 5, "https") == 0;
        const std::wstring whost(host.begin(), host.end()), wpath(path.begin(), path.end());
        H s = open(L"PokemonCoop", 0 /*default proxy*/, nullptr, nullptr, 0);
        H c = s ? connect(s, whost.c_str(), tls ? 443 : 80, 0) : nullptr;
        H r = c ? openReq(c, L"POST", wpath.c_str(), nullptr, nullptr, nullptr, tls ? 0x00800000 /*SECURE*/ : 0) : nullptr;
        if (r) {
            if (timeouts) {
                timeouts(r, 10000, 10000, 10000, 10000);
            }
            std::string b = body;
            if (send(r, L"Content-Type: application/json", DWORD(-1), &b[0], DWORD(b.size()), DWORD(b.size()), 0) && recv(r, nullptr)) {
                char buf[1024];
                DWORD got = 0;
                while (read(r, buf, sizeof(buf), &got) && got > 0 && out.size() < 4096) {
                    out.append(buf, got);
                }
            }
        }
        if (r) close(r);
        if (c) close(c);
        if (s) close(s);
    }
    FreeLibrary(lib);
    return out;
#else
    int fd[2];
    if (pipe(fd) != 0) {
        return std::string();
    }
    const pid_t pid = fork();
    if (pid < 0) {
        close(fd[0]);
        close(fd[1]);
        return std::string();
    }
    if (pid == 0) {
        dup2(fd[1], 1);
        const int nul = open("/dev/null", O_WRONLY);
        if (nul >= 0) {
            dup2(nul, 2);
        }
        close(fd[0]);
        close(fd[1]);
        execlp("curl", "curl", "-s", "-m", "12", "-X", "POST", "-H", "Content-Type: application/json", "-d", body.c_str(),
               u.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    close(fd[1]);
    std::string out;
    char buf[1024];
    ssize_t n;
    while ((n = read(fd[0], buf, sizeof(buf))) > 0 && out.size() < 4096) {
        out.append(buf, size_t(n));
    }
    close(fd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    return out;
#endif
}

// The host: drop the new room code under the game's key.
inline bool put(const std::string& origin, const std::string& secret, const std::string& code) {
    if (!codeOk(origin) || !secretOk(secret) || !codeOk(code)) {
        return false;
    }
    return post("{\"action\":\"put\",\"key\":\"" + keyOf(origin, secret) + "\",\"code\":\"" + code + "\"}").find("\"ok\":true") !=
           std::string::npos;
}

// A joiner: the code the host dropped, "" when there is none (or the network fails).
inline std::string get(const std::string& origin, const std::string& secret) {
    if (!codeOk(origin) || !secretOk(secret)) {
        return std::string();
    }
    const std::string r = post("{\"action\":\"get\",\"key\":\"" + keyOf(origin, secret) + "\"}");
    const size_t p = r.find("\"code\":\"");
    if (p == std::string::npos) {
        return std::string();
    }
    const size_t b = p + 8, e = r.find('"', b);
    const std::string c = e == std::string::npos ? std::string() : r.substr(b, e - b);
    return codeOk(c) ? c : std::string();
}

}  // namespace CoopRescue

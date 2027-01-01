// Standalone host for plugins/photon_universal/photon_local_server.h.
// Runs the local Photon server in the console so a real Photon client can be pointed at it.
//
//   photon_local_host [-v]              one server: 5058/5055/5056 (+ 27000-27002)
//   photon_local_host -pair [-v]        two servers joined by an in-process loopback transport,
//                                       standing in for two players' machines on Steam:
//                                       A = 5058/5055/5056, B = 6058/6055/6056.
//   photon_local_host -trio [-kill ms] [-crash]
//                                       three servers (C = 7058/7055/7056); with -kill, server A
//                                       shuts down after `ms` -- the room's host leaving (with
//                                       -crash, without a BYE, so the others must time it out).
#include "../plugins/photon_universal/photon_local_server.h"
#include <deque>
#include <mutex>

static void Log(const char* s) { printf("%s\n", s); fflush(stdout); }

// The hub stands in for Steam: a message queue per player and the room directory.
struct Hub {
    std::mutex mu;
    std::map<uint64_t, std::deque<std::pair<uint64_t, std::vector<uint8_t>>>> inbox;
    std::map<uint64_t, std::vector<UcoPhotonLocal::RoomAd>> ads;   // published, per host
    std::set<uint64_t> down;                                       // stopped servers
};

struct LoopTransport : UcoPhotonLocal::ITransport {
    Hub* hub; uint64_t self;
    std::vector<UcoPhotonLocal::RoomAd> seen;     // the directory as of the last refresh
    uint32_t version = 0; bool refresh = false;
    LoopTransport(Hub* h, uint64_t id) : hub(h), self(id) {}
    uint64_t Self() override { return self; }
    void Send(uint64_t to, const std::vector<uint8_t>& f, bool) override
    {
        std::lock_guard<std::mutex> g(hub->mu);
        if (!hub->down.count(to) && !hub->down.count(self)) hub->inbox[to].push_back({ self, f });
    }
    bool Receive(uint64_t& from, std::vector<uint8_t>& f) override
    {
        std::lock_guard<std::mutex> g(hub->mu);
        auto& q = hub->inbox[self];
        if (q.empty()) return false;
        from = q.front().first; f = std::move(q.front().second); q.pop_front();
        return true;
    }
    uint64_t FindRoomHost(const std::string& app, const std::string& room) override
    {
        for (auto& ad : seen) if (UcoPhotonLocal::AdMatches(ad, app, room)) return ad.host;
        return 0;
    }
    void ListRooms(const std::string& app, std::vector<UcoPhotonLocal::RoomAd>& out) override
    {
        for (auto& ad : seen) if (ad.app == app) out.push_back(ad);
    }
    void RefreshDirectory() override { refresh = true; }
    uint32_t DirectoryVersion() override { return version; }
    void RoomsChanged(const std::vector<UcoPhotonLocal::RoomAd>& rooms) override
    {
        std::lock_guard<std::mutex> g(hub->mu);
        hub->ads[self] = rooms;
    }
    void Pump() override
    {
        if (!refresh) return;                       // a refresh lands on the next tick, like Steam's
        refresh = false;
        std::lock_guard<std::mutex> g(hub->mu);
        seen.clear();
        for (auto& kv : hub->ads) if (!hub->down.count(kv.first)) seen.insert(seen.end(), kv.second.begin(), kv.second.end());
        version++;
    }
};

int main(int argc, char** argv)
{
    int n = 1, killMs = 0; bool crash = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) UcoPhotonLocal::g_Verbose = true;
        if (!strcmp(argv[i], "-pair")) n = 2;
        if (!strcmp(argv[i], "-trio")) n = 3;
        if (!strcmp(argv[i], "-kill") && i + 1 < argc) killMs = atoi(argv[++i]);
        if (!strcmp(argv[i], "-crash")) crash = true;   // A vanishes without saying BYE
    }
    UcoPhotonLocal::g_Log = Log;
    Hub hub;
    UcoPhotonLocal::Server srv[3];
    LoopTransport* tx[3] = { new LoopTransport(&hub, 1001), new LoopTransport(&hub, 2002), new LoopTransport(&hub, 3003) };
    const char* tags[3] = { " [A]", " [B]", " [C]" };
    for (int i = 0; i < n && n > 1; i++) { srv[i].SetTransport(tx[i]); srv[i].SetTag(tags[i]); }
    if (!srv[0].Start()) return 1;
    if (n > 1 && !srv[1].Start(6058, 6055, 6056, false)) return 1;
    if (n > 2 && !srv[2].Start(7058, 7055, 7056, false)) return 1;
    printf("running %d server(s) -- Ctrl+C to stop\n", n); fflush(stdout);
    if (killMs) {
        Sleep(killMs);
        printf("=== stopping server A (the room's host %s)\n", crash ? "crashes" : "leaves"); fflush(stdout);
        if (crash) { std::lock_guard<std::mutex> g(hub.mu); hub.down.insert(1001); }
        srv[0].Stop();
        { std::lock_guard<std::mutex> g(hub.mu); hub.down.insert(1001); }
    }
    for (;;) Sleep(1000);
}

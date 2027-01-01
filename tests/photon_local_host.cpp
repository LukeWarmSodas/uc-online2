// Standalone host for plugins/photon_universal/photon_local_server.h.
// Runs the local Photon server in the console so a real Photon client can be pointed at it.
//
//   photon_local_host [-v]          one server: 5058/5055/5056 (+ 27000-27002)
//   photon_local_host -pair [-v]    two servers joined by an in-process loopback transport,
//                                   standing in for two players' machines on Steam:
//                                   A = 5058/5055/5056, B = 6058/6055/6056. A client on B
//                                   joining a room created on A gets relayed to A.
#include "../plugins/photon_universal/photon_local_server.h"
#include <deque>
#include <mutex>

static void Log(const char* s) { printf("%s\n", s); fflush(stdout); }

// Both "machines" share one hub: a message queue per player and the room directory that
// Steam lobby data provides in the plugin.
struct Hub {
    std::mutex mu;
    std::map<uint64_t, std::deque<std::pair<uint64_t, std::vector<uint8_t>>>> inbox;
    std::map<std::string, uint64_t> rooms;   // app \n room -> host
};

struct LoopTransport : UcoPhotonLocal::ITransport {
    Hub* hub; uint64_t self;
    LoopTransport(Hub* h, uint64_t id) : hub(h), self(id) {}
    uint64_t Self() override { return self; }
    void Send(uint64_t to, const std::vector<uint8_t>& f, bool) override
    {
        std::lock_guard<std::mutex> g(hub->mu);
        hub->inbox[to].push_back({ self, f });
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
        std::lock_guard<std::mutex> g(hub->mu);
        auto it = hub->rooms.find(app + "\n" + room);
        return it != hub->rooms.end() ? it->second : 0;
    }
    void RoomsChanged(const std::vector<std::pair<std::string, std::string>>& rooms) override
    {
        std::lock_guard<std::mutex> g(hub->mu);
        for (auto it = hub->rooms.begin(); it != hub->rooms.end();) it = it->second == self ? hub->rooms.erase(it) : std::next(it);
        for (auto& r : rooms) hub->rooms[r.first + "\n" + r.second] = self;
    }
};

int main(int argc, char** argv)
{
    bool pair = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) UcoPhotonLocal::g_Verbose = true;
        if (!strcmp(argv[i], "-pair")) pair = true;
    }
    UcoPhotonLocal::g_Log = Log;
    UcoPhotonLocal::Server a, b;
    Hub hub;
    LoopTransport ta(&hub, 1001), tb(&hub, 2002);
    if (pair) { a.SetTransport(&ta); a.SetTag(" [A]"); b.SetTransport(&tb); b.SetTag(" [B]"); }
    if (!a.Start()) return 1;
    if (pair && !b.Start(6058, 6055, 6056, false)) return 1;
    printf("running%s -- Ctrl+C to stop\n", pair ? " (pair: A=1001 on 5058, B=2002 on 6058)" : ""); fflush(stdout);
    for (;;) Sleep(1000);
}

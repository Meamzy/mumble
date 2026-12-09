#include "ScreenShareBudget.h"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using screen_share::Clock;
using screen_share::RateBudget;

namespace {
void require(bool condition, const char *description) {
    if (condition) return;
    std::cerr << "FAIL: " << description << '\n';
    std::exit(1);
}
}

int main() {
    const Clock::time_point t{};
    RateBudget input(1000, 10, 500ms, t);
    require(!input.take(501, 1, t), "byte capacity");
    require(input.take(500, 1, t), "failed byte reservation leaves both budgets intact");
    require(input.take(0, 4, t), "concurrent byte and packet budgets");
    require(!input.take(0, 1, t), "independent packet capacity");
    require(!input.take(100, 2, t + 100ms), "failed packet reservation leaves refilled bytes intact");
    require(input.take(100, 1, t + 100ms), "refilling both budgets");
    require(!input.take(0, 1, t), "earlier sample does not refill the budget");
    require(!input.take(501, 1, t + 10s), "long waits cannot accumulate excess burst credit");

    RateBudget fanout(1000, 10, 1s, t);
    require(!fanout.take(200, 8, t), "fanout is atomic when not all copies fit");
    require(fanout.take(125, 8, t), "all eight copies are accounted");
    require(!fanout.take(1, 1, t), "no budget for an extra viewer copy");

    RateBudget shared(8000, 800, 500ms, t);
    std::atomic<int> accepted{0};
    std::vector<std::thread> senders;
    for (int sender = 0; sender < 8; ++sender) {
        senders.emplace_back([&] {
            for (int packet = 0; packet < 100; ++packet) {
                if (shared.take(10, 1, t)) ++accepted;
            }
        });
    }
    for (auto &sender : senders) sender.join();
    require(accepted == 400, "shared budget stays bounded with concurrent callbacks");
    std::cout << "PASS: rate budget boundaries, fanout, and concurrent accounting\n";
}

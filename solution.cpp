// Codeforces 2291A - Multi-Agent Collaboration Routing (C++20)
#include <algorithm>
#include <bit>
#include <bitset>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <numeric>
#include <random>
#include <utility>
#include <vector>

namespace {
constexpr int kMaxAgents = 500;
using Mask = std::bitset<kMaxAgents>;
using Order = std::vector<int>;
using Clock = std::chrono::steady_clock;

struct Agent {
    int length, price, left, right;
    Mask predecessors;
};
struct Edge {
    double gain = 0, risk = 0;
};
struct Value {
    long long cost = std::numeric_limits<long long>::max();
    double score = -std::numeric_limits<double>::infinity();
};

struct Instance {
    int n;
    long long budget, baseCost = 0;
    double quality = 0;
    std::vector<Agent> agents;
    std::vector<std::vector<Edge>> edges;

    void read() {
        int context;
        std::cin >> n >> context >> budget;
        agents.resize(n);
        edges.assign(n, std::vector<Edge>(n));
        for (auto& a : agents) {
            double q;
            int outputPrice;
            std::cin >> q >> a.length >> a.price >> outputPrice;
            quality += q;
            baseCost += 1LL * context * a.price + 1LL * a.length * outputPrice;
        }
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j)
                std::cin >> edges[i][j].gain;
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j)
                std::cin >> edges[i][j].risk;
        int m;
        std::cin >> m;
        while (m--) {
            int from, to;
            std::cin >> from >> to;
            agents[to - 1].predecessors.set(from - 1);
        }
        for (auto& a : agents) {
            std::cin >> a.left >> a.right;
            --a.left;
            --a.right;
        }
        // Close the dependency relation, then tighten windows along every path.
        for (int k = 0; k < n; ++k)
            for (auto& a : agents)
                if (a.predecessors[k])
                    a.predecessors |= agents[k].predecessors;
        Order topo(n);
        std::iota(topo.begin(), topo.end(), 0);
        std::stable_sort(topo.begin(), topo.end(),
                         [&](int a, int b) { return agents[a].predecessors.count() < agents[b].predecessors.count(); });
        for (int b : topo)
            for (int a : topo)
                if (agents[b].predecessors[a])
                    agents[b].left = std::max(agents[b].left, agents[a].left + 1);
        for (auto it = topo.rbegin(); it != topo.rend(); ++it)
            for (int a : topo)
                if (agents[*it].predecessors[a])
                    agents[a].right = std::min(agents[a].right, agents[*it].right - 1);
    }

    Value evaluate(const Order& order) const {
        Mask seen;
        long long cost = baseCost, length = 0;
        double gain = quality, risk = 0;
        for (int k = 0; k < n; ++k) {
            int id = order[k];
            const auto& a = agents[id];
            if (k < a.left || k > a.right || (a.predecessors & ~seen).any())
                return {};
            seen.set(id);
            cost += length * a.price;
            length += a.length;
            if (k > 0) {
                const auto& edge = edges[order[k - 1]][id];
                gain += edge.gain;
                risk += edge.risk;
            }
        }
        // The denominator and the factor 100 are constant for the instance.
        return {cost, std::log(std::max(gain, 1e-300)) - double(cost) / budget - 0.002 * risk};
    }

    // Reserve every saturated prefix of remaining deadlines. Within it we can
    // favor cheap token order (high input price / short output) or a good edge.
    Order construct(std::mt19937& rng, double edgeWeight, double noise) const {
        std::uniform_real_distribution<double> unit(0, 1);
        std::vector<int> due(n, 0);
        for (const auto& a : agents)
            ++due[a.right];
        Mask used;
        Order order;
        for (int k = 0; k < n; ++k) {
            int cutoff = k, count = 0;
            for (; cutoff < n; ++cutoff) {
                count += due[cutoff];
                if (count == cutoff - k + 1)
                    break;
            }
            int choice = -1;
            double best = -std::numeric_limits<double>::infinity();
            for (int i = 0; i < n; ++i) {
                const auto& a = agents[i];
                if (used[i] || a.left > k || a.right < k || a.right > cutoff || (a.predecessors & ~used).any())
                    continue;
                // Zero output adds no cost to successors. Give it priority over
                // every positive-length agent in the pure cost construction.
                double priority = a.length == 0 ? std::log(10001.0) : std::log(double(a.price) / a.length);
                if (!order.empty()) {
                    const auto& e = edges[order.back()][i];
                    priority += edgeWeight * (e.gain / (quality / n + 50) - 0.002 * n * e.risk);
                }
                priority += noise * unit(rng);
                if (priority > best) {
                    best = priority;
                    choice = i;
                }
            }
            if (choice < 0)
                return {};
            order.push_back(choice);
            used.set(choice);
            --due[agents[choice].right];
        }
        return order;
    }

    // For a fixed prefix set, its output length is fixed. Only the cheapest
    // prefix can improve the minimum cost of any completion of that set.
    Order cheapestSmallOrder() const {
        const unsigned states = 1u << n;
        std::vector<long long> cost(states, budget + 1);
        std::vector<int> length(states), parent(states, -1);
        std::vector<unsigned> predecessors(n);
        for (int i = 0; i < n; ++i)
            predecessors[i] = static_cast<unsigned>(agents[i].predecessors.to_ulong());
        cost[0] = baseCost;
        for (unsigned mask = 0; mask < states; ++mask) {
            if (mask)
                length[mask] = length[mask & (mask - 1)] + agents[std::countr_zero(mask)].length;
            if (cost[mask] > budget)
                continue;
            int k = std::popcount(mask);
            for (unsigned free = (states - 1) ^ mask; free; free &= free - 1) {
                int i = std::countr_zero(free);
                const auto& a = agents[i];
                if (a.left > k || a.right < k || (predecessors[i] & ~mask))
                    continue;
                unsigned next = mask | (1u << i);
                long long candidate = cost[mask] + 1LL * length[mask] * a.price;
                if (candidate < cost[next]) {
                    cost[next] = candidate;
                    parent[next] = i;
                }
            }
        }
        Order order;
        for (unsigned mask = states - 1; mask;) {
            int i = parent[mask];
            if (i < 0)
                return {};
            order.push_back(i);
            mask ^= 1u << i;
        }
        std::reverse(order.begin(), order.end());
        return order;
    }
};

Order solve(const Instance& p, Clock::time_point deadline) {
    std::mt19937 rng(2291);
    std::uniform_real_distribution<double> unit(0, 1);
    Value best;
    Order answer;
    auto record = [&](const Order& order, Value v) {
        if (v.cost == std::numeric_limits<long long>::max())
            return;
        const long long excess = std::max(0LL, v.cost - p.budget);
        const long long bestExcess = std::max(0LL, best.cost - p.budget);
        if (excess < bestExcess || (excess == bestExcess && v.score > best.score)) {
            answer = order;
            best = v;
        }
    };
    Order order(p.n);
    std::iota(order.begin(), order.end(), 0);
    if (p.n <= 10) {
        do {
            record(order, p.evaluate(order));
        } while (std::next_permutation(order.begin(), order.end()));
        return answer;
    }
    record(order, p.evaluate(order));
    auto seed = [&](Order candidate) {
        if (!candidate.empty())
            record(candidate, p.evaluate(candidate));
    };
    seed(p.construct(rng, 0, 0));
    seed(p.construct(rng, 8, 0));
    if (p.n <= 20 && best.cost > p.budget)
        seed(p.cheapestSmallOrder());
    if (std::all_of(p.agents.begin(), p.agents.end(), [](const Agent& a) { return a.left == a.right; }))
        return answer;

    const int steps = 160 * p.n;
    for (int epoch = 0; Clock::now() < deadline; ++epoch) {
        order = answer;
        if (epoch % 3 == 0 || order.empty()) {
            Order fresh = p.construct(rng, epoch % 2 ? unit(rng) * 3 : 0, 4 * unit(rng));
            if (!fresh.empty())
                order = std::move(fresh);
        }
        if (order.empty())
            continue;
        Value current = p.evaluate(order);
        record(order, current);
        const bool repair = best.cost > p.budget;
        auto energy = [&](Value v) {
            const double fraction = double(v.cost) / p.budget;
            return repair ? -fraction : v.score - 16 * std::max(0.0, fraction - 1);
        };
        double temperature = repair ? 0.4 / p.n : 0.06;
        const double cooling = std::pow(0.0001, 1.0 / steps);
        Order trial(p.n);
        for (int s = 0; s < steps; ++s, temperature *= cooling) {
            if ((s & 255) == 0 && Clock::now() >= deadline)
                return answer;
            int lo = rng() % p.n, hi = rng() % p.n;
            if ((s & 3) == 0)
                hi = std::min(p.n - 1, lo + 1 + int(rng() % 5));
            if (lo > hi)
                std::swap(lo, hi);
            if (lo == hi)
                continue;
            trial = order;
            switch (rng() % 4) {
            case 0:
                std::swap(trial[lo], trial[hi]);
                break;
            case 1:
                std::rotate(trial.begin() + lo, trial.begin() + lo + 1, trial.begin() + hi + 1);
                break;
            case 2:
                std::rotate(trial.begin() + lo, trial.begin() + hi, trial.begin() + hi + 1);
                break;
            default: {
                int mid = lo + 1 + rng() % (hi - lo);
                std::rotate(trial.begin() + lo, trial.begin() + mid, trial.begin() + hi + 1);
            }
            }
            Value candidate = p.evaluate(trial);
            if (candidate.cost == std::numeric_limits<long long>::max())
                continue;
            record(trial, candidate);
            double delta = energy(candidate) - energy(current);
            if (delta >= 0 || unit(rng) < std::exp(delta / temperature)) {
                order.swap(trial);
                current = candidate;
            }
        }
    }
    return answer;
}
} // namespace

int main() {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
    const auto deadline = Clock::now() + std::chrono::milliseconds(3800);
    Instance p;
    p.read();
    const Order order = solve(p, deadline);
    for (std::size_t i = 0; i < order.size(); ++i)
        std::cout << (i ? " " : "") << order[i] + 1;
    std::cout << '\n';
}

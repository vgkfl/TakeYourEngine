#include <atomic>
#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

#include <oneapi/tbb/flow_graph.h>

int main() {
    std::atomic<std::size_t> executions{0};
    const auto runGraph = [&]() {
        oneapi::tbb::flow::graph graph;
        oneapi::tbb::flow::broadcast_node<
            oneapi::tbb::flow::continue_msg> source(graph);
        auto terminal = std::make_unique<oneapi::tbb::flow::continue_node<
            oneapi::tbb::flow::continue_msg>>(
            graph,
            [&](const oneapi::tbb::flow::continue_msg&) {
                executions.fetch_add(1, std::memory_order_relaxed);
                return oneapi::tbb::flow::continue_msg{};
            });
        std::vector<std::unique_ptr<oneapi::tbb::flow::continue_node<
            oneapi::tbb::flow::continue_msg>>> nodes;
        nodes.reserve(65);
        for (std::size_t index = 0; index < 64; ++index) {
            nodes.push_back(std::make_unique<
                oneapi::tbb::flow::continue_node<
                    oneapi::tbb::flow::continue_msg>>(
                graph,
                [&](const oneapi::tbb::flow::continue_msg&) {
                    for (std::size_t spin = 0; spin < 4096; ++spin) {
                        std::atomic_signal_fence(
                            std::memory_order_seq_cst);
                    }
                    executions.fetch_add(1, std::memory_order_relaxed);
                    return oneapi::tbb::flow::continue_msg{};
                }));
            oneapi::tbb::flow::make_edge(source, *nodes.back());
            oneapi::tbb::flow::make_edge(*nodes.back(), *terminal);
        }
        source.try_put(oneapi::tbb::flow::continue_msg{});
        graph.wait_for_all();
    };

    for (std::size_t iteration = 0; iteration < 256; ++iteration) {
        runGraph();
    }
    for (std::size_t iteration = 0; iteration < 256; ++iteration) {
        std::jthread worker(runGraph);
    }
    return executions.load(std::memory_order_relaxed) == 512 * 65 ? 0 : 1;
}

// Python batch interface for the LOB matching engine.
//
// Every entry point takes or returns whole numpy arrays so one Python call
// can process thousands of messages; the per-call pybind11 overhead is
// measured in reports/summary.json ("binding").
//
// Column layouts are mirrored as named constants in python/lobmm/events.py.

#include "lob/lobster.hpp"
#include "lob/matching_engine.hpp"

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace py = pybind11;

namespace {

using InputArray =
    py::array_t<std::int64_t, py::array::c_style | py::array::forcecast>;
using OutputArray = py::array_t<std::int64_t>;

constexpr py::ssize_t kEventColumns = 11;
constexpr py::ssize_t kCommandColumns = 5;

enum Op : std::int64_t {
    kLimit = 0,
    kMarket = 1,
    kCancel = 2,
    kReduce = 3,
    kModify = 4,
    kExecute = 5,
};

lob::Side to_side(std::int64_t value) {
    return value == 0 ? lob::Side::Buy : lob::Side::Sell;
}

OutputArray events_array(const std::vector<lob::Event>& events) {
    const auto rows = static_cast<py::ssize_t>(events.size());
    OutputArray output({rows, kEventColumns});
    auto data = output.mutable_unchecked<2>();
    for (py::ssize_t i = 0; i < rows; ++i) {
        const lob::Event& event = events[static_cast<std::size_t>(i)];
        data(i, 0) = static_cast<std::int64_t>(event.type);
        data(i, 1) = static_cast<std::int64_t>(event.side);
        data(i, 2) = static_cast<std::int64_t>(event.incoming_id);
        data(i, 3) = static_cast<std::int64_t>(event.resting_id);
        data(i, 4) = static_cast<std::int64_t>(event.buyer_id);
        data(i, 5) = static_cast<std::int64_t>(event.seller_id);
        data(i, 6) = static_cast<std::int64_t>(event.price);
        data(i, 7) = static_cast<std::int64_t>(event.bid);
        data(i, 8) = static_cast<std::int64_t>(event.ask);
        data(i, 9) = event.quantity;
        data(i, 10) = static_cast<std::int64_t>(event.reason);
    }
    return output;
}

template <typename Book>
OutputArray depth_array(const Book& book, py::ssize_t levels) {
    if (levels < 0) throw std::invalid_argument("levels must be non-negative");
    OutputArray output({levels, py::ssize_t{4}});
    auto data = output.mutable_unchecked<2>();
    for (py::ssize_t i = 0; i < levels; ++i) {
        for (py::ssize_t j = 0; j < 4; ++j) data(i, j) = 0;
    }
    py::ssize_t level = 0;
    book.visit_asks(
        [&](std::uint64_t price, const lob::PriceLevel& price_level) {
            data(level, 0) = static_cast<std::int64_t>(price);
            data(level, 1) = price_level.quantity();
            ++level;
        },
        static_cast<std::size_t>(levels));
    level = 0;
    book.visit_bids(
        [&](std::uint64_t price, const lob::PriceLevel& price_level) {
            data(level, 2) = static_cast<std::int64_t>(price);
            data(level, 3) = price_level.quantity();
            ++level;
        },
        static_cast<std::size_t>(levels));
    return output;
}

void require_columns(const InputArray& array, py::ssize_t columns,
                     const char* name) {
    if (array.ndim() != 2 || array.shape(1) != columns) {
        throw std::invalid_argument(std::string(name) + " must have shape (n, " +
                                    std::to_string(columns) + ")");
    }
}

class PyMatchingEngine {
public:
    PyMatchingEngine(std::size_t order_capacity, std::size_t event_capacity,
                     std::uint64_t tick_size)
        : engine_(order_capacity, event_capacity, tick_size) {}

    // Mixed command stream, shape (n, 5): op, id, side, price, quantity.
    // op: 0 limit, 1 market, 2 cancel, 3 reduce (partial cancel),
    //     4 modify, 5 execute. side: 0 buy, 1 sell (ignored where unused).
    OutputArray batch(const InputArray& commands) {
        require_columns(commands, kCommandColumns, "commands");
        const auto rows = commands.unchecked<2>();
        for (py::ssize_t i = 0; i < rows.shape(0); ++i) {
            if (rows(i, 0) < kLimit || rows(i, 0) > kExecute) {
                throw std::invalid_argument("unknown op code in row " +
                                            std::to_string(i));
            }
            if (rows(i, 2) != 0 && rows(i, 2) != 1) {
                throw std::invalid_argument("side must be 0 or 1 in row " +
                                            std::to_string(i));
            }
        }
        engine_.clear_events();
        {
            py::gil_scoped_release release;
            for (py::ssize_t i = 0; i < rows.shape(0); ++i) {
                const auto id = static_cast<std::uint64_t>(rows(i, 1));
                const lob::Side side = to_side(rows(i, 2));
                const auto price = static_cast<std::uint64_t>(rows(i, 3));
                const std::int64_t quantity = rows(i, 4);
                switch (rows(i, 0)) {
                    case kLimit: engine_.add_limit(id, side, price, quantity); break;
                    case kMarket: engine_.add_market(id, side, quantity); break;
                    case kCancel: engine_.cancel(id); break;
                    case kReduce: engine_.reduce(id, quantity); break;
                    case kModify: engine_.modify(id, price, quantity); break;
                    case kExecute: engine_.execute(id, quantity); break;
                    default: break;
                }
            }
        }
        return events_array(engine_.events());
    }

    // Shape (n, 4): id, side, price, quantity.
    OutputArray batch_limits(const InputArray& arrivals) {
        require_columns(arrivals, 4, "limit batch");
        const auto rows = arrivals.unchecked<2>();
        InputArray commands({rows.shape(0), kCommandColumns});
        auto out = commands.mutable_unchecked<2>();
        for (py::ssize_t i = 0; i < rows.shape(0); ++i) {
            out(i, 0) = kLimit;
            out(i, 1) = rows(i, 0);
            out(i, 2) = rows(i, 1);
            out(i, 3) = rows(i, 2);
            out(i, 4) = rows(i, 3);
        }
        return batch(commands);
    }

    // Shape (n, 3): id, side, quantity.
    OutputArray batch_markets(const InputArray& arrivals) {
        require_columns(arrivals, 3, "market batch");
        const auto rows = arrivals.unchecked<2>();
        InputArray commands({rows.shape(0), kCommandColumns});
        auto out = commands.mutable_unchecked<2>();
        for (py::ssize_t i = 0; i < rows.shape(0); ++i) {
            out(i, 0) = kMarket;
            out(i, 1) = rows(i, 0);
            out(i, 2) = rows(i, 1);
            out(i, 3) = 0;
            out(i, 4) = rows(i, 2);
        }
        return batch(commands);
    }

    OutputArray cancel(std::uint64_t id) {
        engine_.clear_events();
        engine_.cancel(id);
        return events_array(engine_.events());
    }

    OutputArray depth(py::ssize_t levels) const {
        return depth_array(engine_.book(), levels);
    }

    std::int64_t quantity(std::uint64_t id) const {
        return engine_.book().quantity(id);
    }

    std::uint64_t best_bid() const { return engine_.book().best_bid(); }
    std::uint64_t best_ask() const { return engine_.book().best_ask(); }
    std::size_t order_count() const { return engine_.book().order_count(); }
    std::uint64_t tick_size() const { return engine_.book().tick_size(); }

private:
    lob::MatchingEngine engine_;
};

class PyLobsterReplay {
public:
    PyLobsterReplay(std::size_t order_capacity, std::uint64_t tick_size)
        : replayer_(order_capacity, tick_size) {}

    void seed(std::int64_t side, std::uint64_t price, std::int64_t size) {
        if (side != 0 && side != 1) throw std::invalid_argument("side must be 0 or 1");
        replayer_.seed(to_side(side), price, size);
    }

    // messages shape (n, 5): type, order_id, size, price, direction.
    // Returns shape (n, 4 * levels): the top `levels` of the book after each
    // message in LOBSTER order-book layout (zeros for empty levels).
    OutputArray apply(const InputArray& messages, py::ssize_t levels) {
        require_columns(messages, 5, "messages");
        if (levels < 0) throw std::invalid_argument("levels must be non-negative");
        const auto rows = messages.unchecked<2>();
        OutputArray snapshots({rows.shape(0), 4 * levels});
        auto out = snapshots.mutable_unchecked<2>();
        {
            py::gil_scoped_release release;
            for (py::ssize_t i = 0; i < rows.shape(0); ++i) {
                replayer_.apply(static_cast<int>(rows(i, 0)),
                                static_cast<std::uint64_t>(rows(i, 1)),
                                rows(i, 2), rows(i, 3),
                                static_cast<int>(rows(i, 4)));
                if (levels > 0) {
                    replayer_.write_levels(static_cast<std::size_t>(levels),
                                           out.mutable_data(i, 0));
                }
            }
        }
        return snapshots;
    }

    OutputArray depth(py::ssize_t levels) const {
        return depth_array(replayer_.book(), levels);
    }

    py::dict stats() const {
        const lob::ReplayStats& s = replayer_.stats();
        py::dict d;
        d["messages"] = s.messages;
        d["adds"] = s.adds;
        d["partial_cancels"] = s.partial_cancels;
        d["deletes"] = s.deletes;
        d["executions"] = s.executions;
        d["hidden_executions"] = s.hidden_executions;
        d["cross_trades"] = s.cross_trades;
        d["halts"] = s.halts;
        d["seed_redirects"] = s.seed_redirects;
        d["unknown_orders"] = s.unknown_orders;
        d["crossed_adds"] = s.crossed_adds;
        d["rejected"] = s.rejected;
        return d;
    }

    std::uint64_t best_bid() const { return replayer_.book().best_bid(); }
    std::uint64_t best_ask() const { return replayer_.book().best_ask(); }
    std::size_t order_count() const { return replayer_.book().order_count(); }

private:
    lob::LobsterReplayer replayer_;
};

}  // namespace

PYBIND11_MODULE(pylob, module) {
    module.doc() = "Python batch interface for the LOB matching engine";

    py::class_<PyMatchingEngine>(module, "MatchingEngine")
        .def(py::init<std::size_t, std::size_t, std::uint64_t>(),
             py::arg("order_capacity") = 1'000'000,
             py::arg("event_capacity") = 4096,
             py::arg("tick_size") = 1)
        .def("batch", &PyMatchingEngine::batch, py::arg("commands"))
        .def("batch_limits", &PyMatchingEngine::batch_limits, py::arg("arrivals"))
        .def("batch_markets", &PyMatchingEngine::batch_markets, py::arg("arrivals"))
        .def("cancel", &PyMatchingEngine::cancel, py::arg("order_id"))
        .def("depth", &PyMatchingEngine::depth, py::arg("levels") = 5)
        .def("quantity", &PyMatchingEngine::quantity, py::arg("order_id"))
        .def_property_readonly("best_bid", &PyMatchingEngine::best_bid)
        .def_property_readonly("best_ask", &PyMatchingEngine::best_ask)
        .def_property_readonly("order_count", &PyMatchingEngine::order_count)
        .def_property_readonly("tick_size", &PyMatchingEngine::tick_size);

    py::class_<PyLobsterReplay>(module, "LobsterReplay")
        .def(py::init<std::size_t, std::uint64_t>(),
             py::arg("order_capacity") = 1'000'000,
             py::arg("tick_size") = 1)
        .def("seed", &PyLobsterReplay::seed, py::arg("side"), py::arg("price"),
             py::arg("size"))
        .def("apply", &PyLobsterReplay::apply, py::arg("messages"),
             py::arg("levels") = 0)
        .def("depth", &PyLobsterReplay::depth, py::arg("levels") = 5)
        .def_property_readonly("stats", &PyLobsterReplay::stats)
        .def_property_readonly("best_bid", &PyLobsterReplay::best_bid)
        .def_property_readonly("best_ask", &PyLobsterReplay::best_ask)
        .def_property_readonly("order_count", &PyLobsterReplay::order_count);
}

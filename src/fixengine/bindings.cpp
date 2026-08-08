#include <pybind11/functional.h>
#include <pybind11/pybind11.h>

#include "session.h"

namespace py = pybind11;
using namespace fixengine;

namespace {

// Wraps a Python callable so it can be stored in a std::function and
// invoked safely from FixSession's background I/O thread, which never
// holds the GIL on its own (it wasn't created by Python). Any Python
// exception raised inside the callback is routed to on_session_error
// instead of propagating out of the (non-Python) thread, which would
// otherwise call std::terminate.
template <typename... Args>
std::function<void(Args...)> gil_safe_callback(py::function fn) {
    return [fn = std::move(fn)](Args... args) {
        py::gil_scoped_acquire acquire;
        try {
            fn(std::forward<Args>(args)...);
        } catch (py::error_already_set &e) {
            e.discard_as_unraisable("fixengine callback");
        }
    };
}

}  // namespace

PYBIND11_MODULE(_fixengine, m) {
    m.doc() = "FIX 4.2 session engine (C++ core, pybind11 bindings)";

    py::register_exception<FixSessionError>(m, "FixSessionError");

    // Exposed mainly so encode()/parse() (checksum + BodyLength handling)
    // can be unit-tested directly from Python, without a socket.
    py::class_<FixMessage>(m, "FixMessage")
        .def(py::init<>())
        .def("set", &FixMessage::set, py::arg("tag"), py::arg("value"))
        .def("has", &FixMessage::has, py::arg("tag"))
        .def("get", &FixMessage::get, py::arg("tag"))
        .def(
            "encode",
            [](const FixMessage &self, const std::string &msg_type, const std::string &sender_comp_id,
               const std::string &target_comp_id, int seq_num) {
                return self.encode(msg_type, sender_comp_id, target_comp_id, seq_num,
                                    std::chrono::system_clock::now());
            },
            py::arg("msg_type"), py::arg("sender_comp_id"), py::arg("target_comp_id"), py::arg("seq_num"))
        .def_static("parse", &FixMessage::parse, py::arg("raw"));

    py::enum_<Role>(m, "Role")
        .value("Initiator", Role::Initiator)
        .value("Acceptor", Role::Acceptor);

    py::enum_<State>(m, "State")
        .value("Disconnected", State::Disconnected)
        .value("AwaitingLogon", State::AwaitingLogon)
        .value("Active", State::Active)
        .value("AwaitingLogoutAck", State::AwaitingLogoutAck)
        .value("LoggedOut", State::LoggedOut);

    py::class_<NewOrderSingle>(m, "NewOrderSingle")
        .def(py::init([](std::string cl_ord_id, std::string symbol, std::string side,
                          double order_qty, std::string ord_type, double price) {
                 NewOrderSingle order;
                 order.cl_ord_id = std::move(cl_ord_id);
                 order.symbol = std::move(symbol);
                 order.side = side.at(0);
                 order.order_qty = order_qty;
                 order.ord_type = ord_type.at(0);
                 order.price = price;
                 return order;
             }),
             py::arg("cl_ord_id"), py::arg("symbol"), py::arg("side"), py::arg("order_qty"),
             py::arg("ord_type") = "2", py::arg("price") = 0.0)
        .def_readwrite("cl_ord_id", &NewOrderSingle::cl_ord_id)
        .def_readwrite("symbol", &NewOrderSingle::symbol)
        .def_property(
            "side", [](const NewOrderSingle &o) { return std::string(1, o.side); },
            [](NewOrderSingle &o, const std::string &v) { o.side = v.at(0); })
        .def_property(
            "ord_type", [](const NewOrderSingle &o) { return std::string(1, o.ord_type); },
            [](NewOrderSingle &o, const std::string &v) { o.ord_type = v.at(0); })
        .def_readwrite("order_qty", &NewOrderSingle::order_qty)
        .def_readwrite("price", &NewOrderSingle::price)
        .def("__repr__", [](const NewOrderSingle &o) {
            return "NewOrderSingle(cl_ord_id=" + o.cl_ord_id + ", symbol=" + o.symbol +
                   ", side=" + std::string(1, o.side) + ", order_qty=" + std::to_string(o.order_qty) +
                   ", ord_type=" + std::string(1, o.ord_type) + ", price=" + std::to_string(o.price) + ")";
        });

    py::class_<ExecutionReport>(m, "ExecutionReport")
        .def(py::init([](std::string order_id, std::string cl_ord_id, std::string exec_id,
                          std::string exec_type, std::string ord_status, std::string symbol,
                          std::string side, double last_shares, double last_px, double leaves_qty,
                          double cum_qty, double avg_px) {
                 ExecutionReport r;
                 r.order_id = std::move(order_id);
                 r.cl_ord_id = std::move(cl_ord_id);
                 r.exec_id = std::move(exec_id);
                 r.exec_type = exec_type.at(0);
                 r.ord_status = ord_status.at(0);
                 r.symbol = std::move(symbol);
                 r.side = side.at(0);
                 r.last_shares = last_shares;
                 r.last_px = last_px;
                 r.leaves_qty = leaves_qty;
                 r.cum_qty = cum_qty;
                 r.avg_px = avg_px;
                 return r;
             }),
             py::arg("order_id"), py::arg("cl_ord_id"), py::arg("exec_id"), py::arg("exec_type"),
             py::arg("ord_status"), py::arg("symbol"), py::arg("side"), py::arg("last_shares") = 0.0,
             py::arg("last_px") = 0.0, py::arg("leaves_qty") = 0.0, py::arg("cum_qty") = 0.0,
             py::arg("avg_px") = 0.0)
        .def_readwrite("order_id", &ExecutionReport::order_id)
        .def_readwrite("cl_ord_id", &ExecutionReport::cl_ord_id)
        .def_readwrite("exec_id", &ExecutionReport::exec_id)
        .def_property(
            "exec_type", [](const ExecutionReport &r) { return std::string(1, r.exec_type); },
            [](ExecutionReport &r, const std::string &v) { r.exec_type = v.at(0); })
        .def_property(
            "ord_status", [](const ExecutionReport &r) { return std::string(1, r.ord_status); },
            [](ExecutionReport &r, const std::string &v) { r.ord_status = v.at(0); })
        .def_readwrite("symbol", &ExecutionReport::symbol)
        .def_property(
            "side", [](const ExecutionReport &r) { return std::string(1, r.side); },
            [](ExecutionReport &r, const std::string &v) { r.side = v.at(0); })
        .def_readwrite("last_shares", &ExecutionReport::last_shares)
        .def_readwrite("last_px", &ExecutionReport::last_px)
        .def_readwrite("leaves_qty", &ExecutionReport::leaves_qty)
        .def_readwrite("cum_qty", &ExecutionReport::cum_qty)
        .def_readwrite("avg_px", &ExecutionReport::avg_px)
        .def("__repr__", [](const ExecutionReport &r) {
            return "ExecutionReport(exec_id=" + r.exec_id + ", cl_ord_id=" + r.cl_ord_id +
                   ", symbol=" + r.symbol + ", cum_qty=" + std::to_string(r.cum_qty) +
                   ", avg_px=" + std::to_string(r.avg_px) + ")";
        });

    py::class_<FixSession>(m, "FixSession")
        .def(py::init<Role, std::string, std::string, int>(), py::arg("role"),
             py::arg("sender_comp_id"), py::arg("target_comp_id"),
             py::arg("heartbeat_interval_sec") = 30)
        .def("connect", &FixSession::connect, py::arg("host"), py::arg("port"),
             py::call_guard<py::gil_scoped_release>(),
             "Initiator: connect and perform the Logon handshake (blocks).")
        .def("accept", &FixSession::accept, py::arg("port"),
             py::call_guard<py::gil_scoped_release>(),
             "Acceptor: accept one connection and perform the Logon handshake (blocks).")
        .def("send_new_order_single", &FixSession::send_new_order_single, py::arg("order"))
        .def("send_execution_report", &FixSession::send_execution_report, py::arg("report"))
        .def("logout", &FixSession::logout, py::arg("text") = "")
        .def("close", &FixSession::close, py::call_guard<py::gil_scoped_release>(),
             "Shuts down the connection and joins the background I/O thread (blocks).")
        .def_property_readonly("state", &FixSession::state)
        .def("on_logon",
             [](FixSession &self, py::function cb) {
                 self.on_logon(gil_safe_callback<>(std::move(cb)));
             })
        .def("on_logout",
             [](FixSession &self, py::function cb) {
                 self.on_logout(gil_safe_callback<>(std::move(cb)));
             })
        .def("on_new_order_single",
             [](FixSession &self, py::function cb) {
                 self.on_new_order_single(gil_safe_callback<NewOrderSingle>(std::move(cb)));
             })
        .def("on_execution_report",
             [](FixSession &self, py::function cb) {
                 self.on_execution_report(gil_safe_callback<ExecutionReport>(std::move(cb)));
             })
        .def("on_session_error",
             [](FixSession &self, py::function cb) {
                 self.on_session_error(gil_safe_callback<std::string>(std::move(cb)));
             })
        .def("on_raw_message", [](FixSession &self, py::function cb) {
            self.on_raw_message(gil_safe_callback<std::string, std::string>(std::move(cb)));
        });
}

#include <pybind11/functional.h>
#include <pybind11/pybind11.h>

#include "server.h"

namespace py = pybind11;
using namespace FtpCommEngine;

namespace {

// Wraps a Python callable so it can be stored in a std::function and
// invoked safely from FtpServer's per-connection background threads,
// which never hold the GIL on their own (they weren't created by
// Python). Any Python exception raised inside the callback is routed to
// discard_as_unraisable instead of propagating out of a non-Python
// thread, which would otherwise call std::terminate. (Same pattern as
// fixengine/bindings.cpp -- duplicated rather than shared, so the two
// extensions stay independent.)
template <typename... Args>
std::function<void(Args...)> gil_safe_callback(py::function fn) {
    return [fn = std::move(fn)](Args... args) {
        py::gil_scoped_acquire acquire;
        try {
            fn(std::forward<Args>(args)...);
        } catch (py::error_already_set &e) {
            e.discard_as_unraisable("ftpcomm callback");
        }
    };
}

}  // namespace

PYBIND11_MODULE(ftp_comm_core, m) {
    m.doc() = "FTP COMM server engine (C++ core, pybind11 bindings)";

    py::class_<FtpServerConfiguration>(m, "FtpServerConfiguration")
        .def(py::init([](std::string listen_address, int port, int max_connections,
                          int data_port_range_start, int data_port_range_end,
                          std::string root_storage_directory) {
                 FtpServerConfiguration config;
                 config.listen_address = std::move(listen_address);
                 config.port = port;
                 config.max_connections = max_connections;
                 config.data_port_range_start = data_port_range_start;
                 config.data_port_range_end = data_port_range_end;
                 config.root_storage_directory = std::move(root_storage_directory);
                 return config;
             }),
             py::arg("listen_address") = "0.0.0.0", py::arg("port") = 2121,
             py::arg("max_connections") = 32, py::arg("data_port_range_start") = 30000,
             py::arg("data_port_range_end") = 30100,
             py::arg("root_storage_directory") = "./repository")
        .def_readwrite("listen_address", &FtpServerConfiguration::listen_address)
        .def_readwrite("port", &FtpServerConfiguration::port)
        .def_readwrite("max_connections", &FtpServerConfiguration::max_connections)
        .def_readwrite("data_port_range_start", &FtpServerConfiguration::data_port_range_start)
        .def_readwrite("data_port_range_end", &FtpServerConfiguration::data_port_range_end)
        .def_readwrite("root_storage_directory", &FtpServerConfiguration::root_storage_directory)
        .def("__repr__", [](const FtpServerConfiguration &c) {
            return "FtpServerConfiguration(listen_address=" + c.listen_address +
                   ", port=" + std::to_string(c.port) + ", root_storage_directory=" +
                   c.root_storage_directory + ")";
        });

    py::class_<FileEvent>(m, "FileEvent")
        .def(py::init<>())
        .def_readwrite("username", &FileEvent::username)
        .def_readwrite("absolute_path", &FileEvent::absolute_path)
        .def_readwrite("size_bytes", &FileEvent::size_bytes)
        .def("__repr__", [](const FileEvent &e) {
            return "FileEvent(username=" + e.username + ", absolute_path=" + e.absolute_path +
                   ", size_bytes=" + std::to_string(e.size_bytes) + ")";
        });

    py::class_<FtpServer>(m, "FtpServer")
        .def(py::init<FtpServerConfiguration>(), py::arg("config"))
        .def("register_user", &FtpServer::register_user, py::arg("username"), py::arg("password"),
             py::arg("isolated_subfolder"),
             "Registers a client account, mapped to root_storage_directory/"
             "{inbound,outbound}/{isolated_subfolder}. Creates both directories immediately.")
        // GIL released: start() does blocking bind()/listen() syscalls (fast,
        // but still real syscalls) and then returns once the background
        // accept-loop thread is spawned; stop() blocks until every
        // background thread (accept loop + all active sessions) has been
        // signalled and joined, which can take a moment under load. Neither
        // should hold the GIL while doing this -- other Python threads
        // (including ones handling on_file_received/on_file_sent callbacks
        // fired from those very sessions) must be free to run.
        .def("start", &FtpServer::start, py::call_guard<py::gil_scoped_release>(),
             "Binds/listens and spawns the background accept loop, then returns.")
        .def("stop", &FtpServer::stop, py::call_guard<py::gil_scoped_release>(),
             "Signals shutdown and blocks until every background thread has stopped.")
        .def_property_readonly("is_running", &FtpServer::is_running)
        .def("on_file_received",
             [](FtpServer &self, py::function cb) {
                 self.on_file_received(gil_safe_callback<FileEvent>(std::move(cb)));
             },
             "Registers a Python handler fired (from a session's background thread) "
             "whenever a STOR upload completes successfully.")
        .def("on_file_sent",
             [](FtpServer &self, py::function cb) {
                 self.on_file_sent(gil_safe_callback<FileEvent>(std::move(cb)));
             },
             "Registers a Python handler fired (from a session's background thread) "
             "whenever a RETR download completes successfully.")
        .def("on_error", [](FtpServer &self, py::function cb) {
            self.on_error(gil_safe_callback<std::string>(std::move(cb)));
        });
}

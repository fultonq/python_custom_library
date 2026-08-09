"""A small FTP-protocol file-repository server, implemented in C++ and
exposed via pybind11 as the compiled module `ftp_comm_core`.

Scope: USER/PASS/SYST/TYPE/PASV/PORT/LIST/STOR/RETR/QUIT only. Every
client is sandboxed to its own
`root_storage_directory/inbound/{isolated_subfolder}` (STOR target) and
`root_storage_directory/outbound/{isolated_subfolder}` (LIST/RETR source)
-- there is no CWD/virtual-filesystem concept. This is a teaching/
internal-tool-grade implementation: plain FTP has no transport encryption,
so it should not be exposed to untrusted networks.
"""

from ftp_comm_core import FileEvent, FtpServer, FtpServerConfiguration

__all__ = [
    "FileEvent",
    "FtpServer",
    "FtpServerConfiguration",
]

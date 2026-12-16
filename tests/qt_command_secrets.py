import shlex
from pathlib import Path

from qt_ssh_hosts import ssh_hosts


def command_secrets(backend_command, connect_host):
    """The literals of a backend command line that name a device.

    The address the backend connects to, every `user@host`, and the hosts of
    an ssh command, which may be written without a user.
    """
    parts = shlex.split(backend_command)
    secrets = [connect_host]
    for index, part in enumerate(parts):
        if "@" in part:
            secrets += [part, part.rsplit("@", 1)[1]]
        if Path(part).name == "ssh":
            secrets += ssh_hosts(parts[index + 1:])
    return secrets

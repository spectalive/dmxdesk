import re

IPV4 = re.compile(r"\b\d{1,3}(?:\.\d{1,3}){3}\b")


def backend_diagnostics(stderr_path, secrets, lines=20):
    """The backend's last stderr lines, with device addresses removed.

    The command may reach a device over SSH, so what it prints can name that
    device or the host it was pointed at; a failure report keeps the reason
    and drops every literal in `secrets` and every IPv4 address.
    """
    with open(stderr_path, errors="replace") as stream:
        tail = stream.read().splitlines()[-lines:]
    text = "\n".join(tail)
    for secret in sorted(filter(None, secrets), key=len, reverse=True):
        text = text.replace(secret, "<host>")
    return IPV4.sub("<ip>", text) or "(backend wrote nothing to stderr)"

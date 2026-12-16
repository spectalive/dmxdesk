SSH_OPTIONS_WITH_VALUE = "BbcDEeFIiJLlmOoPpQRSWw"


def ssh_hosts(arguments):
    """The machines an ssh command line names: its destination and any -J jumps.

    `arguments` is what follows `ssh`. The destination is its first argument
    that is neither an option nor an option's value.
    """
    hosts = []
    rest = iter(arguments)
    for part in rest:
        if not part.startswith("-"):
            hosts.append(part)
            break
        # Flags can be joined ("-vp 22"); the first that takes a value ends the group.
        taking = next((i for i, c in enumerate(part) if c in SSH_OPTIONS_WITH_VALUE), None)
        if taking is None:
            continue
        value = part[taking + 1:] or next(rest, "")
        if part[taking] == "J":
            hosts += value.split(",")
    names = []
    for host in hosts:
        name = host.removeprefix("ssh://").rsplit("@", 1)[-1]
        head, colon, port = name.rpartition(":")
        names.append(head.strip("[]") if colon and port.isdigit() else name)
    return [name for name in names if name]

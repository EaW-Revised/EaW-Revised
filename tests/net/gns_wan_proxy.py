"""The receive step of the userspace UDP proxies between two GNS processes (the WAN fixtures)."""


def receive(proxy, size=65536):
    """One datagram as (packet, source), or None when there is none to forward.

    Windows reports an ICMP "port unreachable" for an earlier sendto as ConnectionResetError on the next recvfrom. It says
    nothing about this datagram socket itself: a peer that has just exited must not end the proxy thread for the other one.
    """
    try:
        return proxy.recvfrom(size)
    except ConnectionResetError:
        return None

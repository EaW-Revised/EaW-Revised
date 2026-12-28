"""The WAN fixtures' proxy thread survives a Windows connection reset, checked without GNS or Windows."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gns_wan_proxy import receive  # noqa: E402

PEER = ("127.0.0.1", 40000)


class ResetOnce:
    """A UDP socket whose first receive reports the reset Windows raises after a peer has gone."""

    def __init__(self):
        self.reset = False

    def recvfrom(self, size):
        if not self.reset:
            self.reset = True
            raise ConnectionResetError(10054, "An existing connection was forcibly closed by the remote host")
        return b"packet"[:size], PEER


class Closed:
    def recvfrom(self, size):
        raise OSError("socket closed")


def main():
    proxy = ResetOnce()
    assert receive(proxy) is None, "a reset is no datagram"
    assert receive(proxy) == (b"packet", PEER), "the next datagram is still received"
    try:
        receive(Closed())
    except OSError:
        pass
    else:
        raise AssertionError("only the connection reset is ignored")
    print("WAN proxy receive passed")


if __name__ == "__main__":
    main()

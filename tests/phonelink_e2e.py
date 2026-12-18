#!/usr/bin/env python3
"""End-to-end test of the FlipCop phone link, with this computer acting as the phone.

Requires Linux + BlueZ, a Flipper running FlipCop with Settings > Phone link = On,
and bleak:  uv run --with bleak python tests/phonelink_e2e.py --pin-file /tmp/pin

Pairing uses a passkey shown on the Flipper's screen. The script registers a BlueZ
agent and waits for the 6-digit PIN to appear in --pin-file (or reads it from stdin
when no file is given).

Checks: discovery, pairing, H/S/D snapshot after SYNC, W toggles watch on a device
(and back), SCAN,0 pauses, SCAN,1 resumes, unknown lines are ignored.
"""
import argparse
import asyncio
import os
import sys
import time

from bleak import BleakClient, BleakScanner
from dbus_fast import BusType
from dbus_fast.aio import MessageBus
from dbus_fast.service import ServiceInterface, method

SERVICE = "ef4dba2a-1115-4b38-8707-9457c3f85aa2"
TX = "6765971e-ad2f-43b0-93a1-3aa4dcda0ed3"
RX = "a2bfe26b-343f-40e8-b5c4-d63f26a5bbf2"
AGENT_PATH = "/flipcop/e2e/agent"


class PinAgent(ServiceInterface):
    """Minimal org.bluez.Agent1 that answers passkey requests."""

    def __init__(self, pin_source):
        super().__init__("org.bluez.Agent1")
        self.pin_source = pin_source

    @method()
    def Release(self):
        pass

    @method()
    def RequestPasskey(self, device: "o") -> "u":  # noqa: F821
        print(f"[agent] passkey requested for {device}", flush=True)
        return int(self.pin_source())

    @method()
    def RequestConfirmation(self, device: "o", passkey: "u"):  # noqa: F821
        print(f"[agent] confirm {passkey:06d}", flush=True)

    @method()
    def RequestAuthorization(self, device: "o"):  # noqa: F821
        pass

    @method()
    def AuthorizeService(self, device: "o", uuid: "s"):  # noqa: F821
        pass

    @method()
    def Cancel(self):
        print("[agent] cancelled", flush=True)


def make_pin_source(pin_file):
    def from_file():
        print(f"[agent] waiting for PIN in {pin_file}", flush=True)
        deadline = time.time() + 90
        while time.time() < deadline:
            if os.path.exists(pin_file):
                pin = open(pin_file).read().strip()
                if pin:
                    os.remove(pin_file)
                    return pin
            time.sleep(0.3)
        raise TimeoutError("no PIN")

    def from_stdin():
        return input("PIN shown on the Flipper: ").strip()

    return from_file if pin_file else from_stdin


async def register_agent(pin_source):
    bus = await MessageBus(bus_type=BusType.SYSTEM).connect()
    bus.export(AGENT_PATH, PinAgent(pin_source))
    intro = await bus.introspect("org.bluez", "/org/bluez")
    mgr = bus.get_proxy_object("org.bluez", "/org/bluez", intro).get_interface(
        "org.bluez.AgentManager1"
    )
    await mgr.call_register_agent(AGENT_PATH, "KeyboardOnly")
    await mgr.call_request_default_agent(AGENT_PATH)
    return bus


class Link:
    def __init__(self, client):
        self.client = client
        self.buf = b""
        self.lines = asyncio.Queue()

    def on_notify(self, _char, data: bytearray):
        self.buf += bytes(data)
        while b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            self.lines.put_nowait(line.decode("utf-8", "replace"))

    async def send(self, line):
        await self.client.write_gatt_char(RX, (line + "\n").encode(), response=True)

    async def expect(self, pred, timeout=10, what="line"):
        deadline = time.time() + timeout
        seen = []
        while time.time() < deadline:
            try:
                line = await asyncio.wait_for(self.lines.get(), deadline - time.time())
            except asyncio.TimeoutError:
                break
            seen.append(line)
            if pred(line):
                return line, seen
        raise AssertionError(f"timed out waiting for {what}; last lines: {seen[-5:]}")


def parse_d(line):
    f = line.split(",")
    return {"slot": int(f[1]), "type": f[2], "mac": f[3], "flags": f[7], "ssid": f[8]}


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pin-file")
    ap.add_argument("--timeout", type=float, default=15)
    args = ap.parse_args()

    bus = await register_agent(make_pin_source(args.pin_file))

    print("scanning...", flush=True)
    dev = await BleakScanner.find_device_by_filter(
        lambda d, adv: bool(d.name and d.name.startswith("FlipCop")), timeout=args.timeout
    )
    assert dev, "no FlipCop device advertising"
    print(f"found {dev.name} {dev.address}", flush=True)

    async with BleakClient(dev, timeout=30) as client:
        try:
            await client.pair()
        except Exception as e:  # already bonded is fine
            print(f"pair(): {e}", flush=True)
        link = Link(client)
        await client.start_notify(TX, link.on_notify)
        mtu = client.mtu_size
        print(f"connected, mtu {mtu}", flush=True)

        await link.send("HELLO,unknown-command")  # must be ignored
        await link.send("SYNC")
        hello, _ = await link.expect(lambda l: l.startswith("H,1,"), what="hello")
        print("hello:", hello)
        status, _ = await link.expect(lambda l: l.startswith("S,"), what="status")
        print("status:", status)
        devices = {}
        t0 = time.time()
        while time.time() - t0 < 6:
            try:
                line = await asyncio.wait_for(link.lines.get(), 1.5)
            except asyncio.TimeoutError:
                break
            if line.startswith("D,"):
                d = parse_d(line)
                devices[d["slot"]] = d
        n_seen = int(status.split(",")[2])
        print(f"snapshot: {len(devices)} devices (status said {n_seen})")
        assert devices, "no D records after SYNC"

        # Watch toggle round trip on an AP with an SSID
        target = next(d for d in devices.values() if d["type"] == "A" and d["ssid"])
        slot = target["slot"]
        was_watched = "W" in target["flags"]
        await link.send(f"W,{slot}")
        line, _ = await link.expect(
            lambda l: l.startswith(f"D,{slot},") and ("W" in parse_d(l)["flags"]) != was_watched,
            what=f"D for slot {slot} with toggled watch",
        )
        print("watch toggled:", line)
        await link.send(f"W,{slot}")
        line, _ = await link.expect(
            lambda l: l.startswith(f"D,{slot},") and ("W" in parse_d(l)["flags"]) == was_watched,
            what=f"D for slot {slot} with watch restored",
        )
        print("watch restored:", line)

        # Empty slot: ignored, Flipper nudges with a status line
        await link.send("W,254")
        await link.expect(lambda l: l.startswith("S,"), what="status after bad slot")

        await link.send("SCAN,0")
        line, _ = await link.expect(lambda l: l.startswith("S,paused,"), what="paused")
        print("scan stopped:", line)
        await link.send("SCAN,1")
        line, _ = await link.expect(
            lambda l: l.startswith("S,starting,") or l.startswith("S,scanning,"), what="resumed"
        )
        print("scan resumed:", line)
        await link.expect(lambda l: l.startswith("S,scanning,"), timeout=20, what="scanning")
        print("ALL PHONE LINK E2E CHECKS PASSED")
    bus.disconnect()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except AssertionError as e:
        print("FAIL:", e)
        sys.exit(1)

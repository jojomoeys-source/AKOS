#!/usr/bin/env python3

import argparse
import heapq
import re
import select
import signal
import socket
import subprocess
import tempfile
import threading
import time
from pathlib import Path


PROJECT = Path(__file__).resolve().parents[1]
CASES = (
    "simple", "capacity-one", "opposite-directions", "same-floor",
    "different-initial-floors", "many-passengers", "simultaneous-calls",
    "dispatcher-retry", "work-period", "reconnect", "observers", "packet-loss",
    "interrupt", "invalid-input", "server-timeout", "client-timeout", "history",
    "extreme-speed",
)


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as descriptor:
        descriptor.bind(("127.0.0.1", 0))
        return descriptor.getsockname()[1]


class Processes:
    def __init__(self, build, directory):
        self.build = build
        self.directory = directory
        self.processes = []

    def start(self, program, *arguments):
        path = self.directory / f"{len(self.processes)}-{program}.txt"
        stream = path.open("w")
        try:
            process = subprocess.Popen(
                [str(self.build / program), *map(str, arguments)],
                cwd=self.directory, stdout=stream, stderr=subprocess.STDOUT,
            )
        finally:
            stream.close()
        self.processes.append((process, path))
        return process, path

    def wait_text(self, item, text, timeout=8):
        process, path = item
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            output = path.read_text()
            if text in output:
                return output
            if process.poll() is not None:
                raise AssertionError(f"Process exited before {text!r}:\n{output}")
            time.sleep(0.01)
        raise AssertionError(f"Missing {text!r}:\n{path.read_text()}")

    def finish(self, item, expected=0, timeout=15):
        process, path = item
        code = process.wait(timeout=timeout)
        output = path.read_text()
        assert code == expected, f"Exit code {code}, expected {expected}:\n{output}"
        return output

    def close(self):
        for process, _ in self.processes:
            if process.poll() is None:
                process.kill()
            process.wait()


class LossyProxy:
    def __init__(self, server_port):
        self.front = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.front.bind(("127.0.0.1", 0))
        self.port = self.front.getsockname()[1]
        self.back = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.back.connect(("127.0.0.1", server_port))
        self.client = None
        self.stopped = threading.Event()
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def run(self):
        number = 0
        first_messages = set()
        delayed = []
        while not self.stopped.is_set():
            readable, _, _ = select.select([self.front, self.back], [], [], 0.01)
            for descriptor in readable:
                try:
                    packet, address = descriptor.recvfrom(65536)
                except OSError:
                    continue
                if descriptor is self.front:
                    self.client = address
                    destination = None
                else:
                    if self.client is None:
                        continue
                    destination = self.client
                number += 1
                kind = packet.split(maxsplit=1)[0]
                key = (descriptor is self.front, kind)
                if key not in first_messages:
                    first_messages.add(key)
                    continue
                if number % 7 == 0:
                    continue
                heapq.heappush(delayed, (time.monotonic() + (0.03 if number % 5 == 0 else 0),
                                        number, packet, destination))
                if number % 11 == 0:
                    heapq.heappush(delayed, (time.monotonic() + 0.02, number + 0.5,
                                            packet, destination))
            while delayed and delayed[0][0] <= time.monotonic():
                _, _, packet, destination = heapq.heappop(delayed)
                try:
                    if destination is None:
                        self.back.send(packet)
                    else:
                        self.front.sendto(packet, destination)
                except OSError:
                    pass

    def close(self):
        self.stopped.set()
        self.thread.join(timeout=2)
        self.front.close()
        self.back.close()


def check_invariants(output, config, complete=True):
    values = list(map(int, config.read_text().split()))
    floors, lift_count, people_count = values[:3]
    capacity = {i + 1: values[3 + i * 2] for i in range(lift_count)}
    position = {i + 1: values[4 + i * 2] for i in range(lift_count)}
    route_offset = 3 + lift_count * 2 + 8
    routes = {i + 1: tuple(values[route_offset + i * 2:route_offset + i * 2 + 2])
              for i in range(people_count)}
    opened = {i: False for i in capacity}
    inside = {i: set() for i in capacity}
    assigned = {}
    delivered = set()
    appeared = set()
    accepted = set()
    for line in output.splitlines():
        match = re.search(r"Request from person (\d+) accepted", line)
        if match:
            person = int(match[1])
            assert person not in accepted, line
            accepted.add(person)
        match = re.search(r"Person (\d+) appeared on floor", line)
        if match:
            person = int(match[1])
            assert person not in appeared, line
            appeared.add(person)
        match = re.search(r"Person (\d+) was assigned to lift (\d+)", line)
        if match:
            person, lift = map(int, match.groups())
            assert person not in assigned, line
            assigned[person] = lift
        match = re.search(r"Person (\d+) could not enter", line)
        if match:
            assigned.pop(int(match[1]), None)
        match = re.search(r"Lift (\d+) moved \w+ and arrived at floor (\d+)", line)
        if match:
            lift, floor = map(int, match.groups())
            assert not opened[lift] and 1 <= floor <= floors, line
            assert abs(position[lift] - floor) == 1, line
            position[lift] = floor
        match = re.search(r"Lift (\d+) (opened|closed) its doors at floor (\d+)", line)
        if match:
            lift, action, floor = match.groups()
            assert position[int(lift)] == int(floor), line
            opened[int(lift)] = action == "opened"
        match = re.search(r"Person (\d+) entered lift (\d+)", line)
        if match:
            person, lift = map(int, match.groups())
            assert opened[lift] and position[lift] == routes[person][0], line
            assert assigned[person] == lift and person not in delivered, line
            assert all(person not in passengers for passengers in inside.values()), line
            inside[lift].add(person)
            assert len(inside[lift]) <= capacity[lift], line
        match = re.search(r"Person (\d+) left lift (\d+) at floor (\d+)", line)
        if match:
            person, lift, floor = map(int, match.groups())
            assert opened[lift] and position[lift] == floor == routes[person][1], line
            assert person in inside[lift], line
            inside[lift].remove(person)
        match = re.search(r"Person (\d+) was delivered to floor (\d+)", line)
        if match:
            person, floor = map(int, match.groups())
            assert person not in delivered and floor == routes[person][1], line
            assert all(person not in passengers for passengers in inside.values()), line
            delivered.add(person)
    if complete:
        assert len(delivered) == people_count, output
        assert f"Delivered: {people_count} of {people_count} people" in output
    return delivered


def run_case(build, case, directory):
    processes = Processes(build, directory)
    proxies = []
    port = free_port()
    common = ["--host", "127.0.0.1", "--port", str(port)]
    try:
        if case == "client-timeout":
            item = processes.start("elevator_monitor", *common, "--timeout-ms", "1000")
            assert "Server response timeout" in processes.finish(item, 1, 4)
            return
        if case == "invalid-input":
            for args in [("--port", "0"), ("--tick-ms", "-1"), ("--unknown", "1"),
                         ("--seed", "abc"), ("--config", "/no/such/config")]:
                processes.finish(processes.start("elevator", *args), 1)
            for text in ["1\n", "999999999999999999999999999999999999999\n",
                         "3\n65\n1\n", "3\n1\n513\n",
                         "3\n1\n1\n0 1\n", "3\n1\n1\n2 1\n0 0\n1\n1\n1\n1\n1\n0\n1 1\n"]:
                path = directory / "bad.txt"
                path.write_text(text)
                processes.finish(processes.start("elevator", "--config", path), 1)
            processes.finish(processes.start("elevator_passenger", "--all", "--person", "1"), 1)
            return

        config = PROJECT / "data" / f"{case}.txt"
        if case in ("reconnect", "observers", "packet-loss", "interrupt"):
            config = directory / "long.txt"
            config.write_text("100\n1\n2\n2 1\n0 0\n1\n1\n1\n1\n2\n0\n1 100\n2 99\n")
        if case == "history":
            config = directory / "history.txt"
            config.write_text("20000\n1\n1\n2 1\n0 0\n100\n1\n1\n1\n2\n0\n1 20000\n")
        if case == "extreme-speed":
            config = directory / "extreme-speed.txt"
            config.write_text("2\n1\n1\n1 1\n0 0\n2147483647\n1\n1\n1\n1\n0\n1 2\n")
        if case == "server-timeout":
            config = PROJECT / "data" / "simple.txt"
        tick_ms = 10 if case != "reconnect" else 15
        server = processes.start("elevator", *common, "--config", config,
            "--log", directory / "events.log", "--start-delay", "600",
            "--tick-ms", tick_ms, "--seed", "42", "--timeout-ms",
            "1500" if case == "server-timeout" else "6000")
        processes.wait_text(server, "UDP server listening")
        if case == "server-timeout":
            output = processes.finish(server, 1, 5)
            assert "Timed out waiting for passenger requests" in output
            return

        if case == "history":
            passenger = processes.start("elevator_passenger", *common, "--all")
            processes.wait_text(server, "arrived at floor 6500")
            monitor = processes.start("elevator_monitor", *common)
            output = processes.finish(server, timeout=20)
            monitor_output = processes.finish(monitor)
            processes.finish(passenger)
            assert "Earlier events are outside the server history" in monitor_output
            assert "Current building state" in monitor_output
            assert "Delivered: 1 of 1 people" in monitor_output
            assert "[Client] Server stopped." in monitor_output
            check_invariants(output, config)
            return

        monitor_args = common
        passenger_args = common
        if case == "packet-loss":
            proxies = [LossyProxy(port), LossyProxy(port)]
            monitor_args = ["--host", "127.0.0.1", "--port", str(proxies[0].port)]
            passenger_args = ["--host", "127.0.0.1", "--port", str(proxies[1].port)]
        monitor = processes.start("elevator_monitor", *monitor_args)
        processes.wait_text(monitor, "Connected to UDP server")
        monitors = [monitor]
        if case in ("observers", "interrupt"):
            monitors.append(processes.start("elevator_monitor", *common))
            processes.wait_text(monitors[-1], "Connected to UDP server")

        if case == "reconnect":
            passenger = processes.start("elevator_passenger", *common, "--person", "1")
            processes.wait_text(server, "Person 1 entered lift")
            passenger[0].kill()
            passenger[0].wait()
            time.sleep(0.15)
            again = processes.start("elevator_passenger", *common, "--person", "1")
            processes.wait_text(again, "Person 1:")
            processes.wait_text(server, "Person 1 was delivered", timeout=8)
            assert "Person 2 appeared" not in server[1].read_text()
            passenger = processes.start("elevator_passenger", *common, "--person", "2")
            passengers = [again, passenger]
        else:
            passengers = [processes.start("elevator_passenger", *passenger_args, "--all")]

        if case == "observers":
            processes.wait_text(server, "Person 1 entered lift")
            monitors[0][0].kill()
            monitors[0][0].wait()
            monitors[0] = processes.start("elevator_monitor", *common)
            processes.wait_text(monitors[0], "Current building state")
        if case == "interrupt":
            processes.wait_text(server, "Person 1 entered lift")
            server[0].send_signal(signal.SIGINT)
        if case == "simple":
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as noise:
                for packet in [b"", b"HELLO broken", b"CALL 0 0 -1", b"x" * 2000,
                               b"HELLO 123 P 99999\n", b"HELLO 123 P 1\x00junk"]:
                    noise.sendto(packet, ("127.0.0.1", port))

        output = processes.finish(server)
        for item in passengers:
            assert "[Client] Server stopped." in processes.finish(item)
        for item in monitors:
            monitor_output = processes.finish(item)
            assert "Simulation summary" in monitor_output, monitor_output
            assert "[Client] Server stopped." in monitor_output, monitor_output
            if case not in ("interrupt", "work-period"):
                assert "All people delivered." in monitor_output
        complete = case not in ("interrupt", "work-period")
        check_invariants(output, config, complete)
        if case == "interrupt":
            assert "Simulation interrupted by user" in output
        elif case == "work-period":
            assert "Configured work period finished" in output
        else:
            assert "All people delivered." in output
        if case == "packet-loss":
            check_invariants(monitors[0][1].read_text(), config)
    finally:
        for proxy in proxies:
            proxy.close()
        processes.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, default=PROJECT / "build")
    parser.add_argument("--case", choices=CASES)
    args = parser.parse_args()
    results = PROJECT / "tests" / "results"
    results.mkdir(exist_ok=True)
    for case in [args.case] if args.case else CASES:
        with tempfile.TemporaryDirectory(prefix=f"{case}-", dir=results) as tmp:
            try:
                run_case(args.build_dir.resolve(), case, Path(tmp).resolve())
            except Exception:
                for file in Path(tmp).glob("*.txt"):
                    print(f"\n{file.name}:\n{file.read_text()}", flush=True)
                raise
        print(f"[PASS] {case}", flush=True)


if __name__ == "__main__":
    main()

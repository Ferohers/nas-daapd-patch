"""Register the ARM lab and verify its Bonjour discovery path on macOS."""
from pathlib import Path
import subprocess
import sys
import time
import uuid


LAB = Path(__file__).resolve().parent.parent / "out" / "lab"
NAME = "DAAP ARM Lab"
HOST = "daap-arm-lab.local."
PORT = "3690"


def observe(*args):
    proc = subprocess.Popen(["dns-sd", *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        time.sleep(2)
    finally:
        proc.terminate()
        data = proc.communicate(timeout=3)[0]
    return data.decode(errors="replace").replace(r"\032", " ").replace(r"\ ", " ")


def register(label, service, ip, fields):
    with (LAB / f"{label}.log").open("w") as log:
        proc = subprocess.Popen([
            "dns-sd", "-P", NAME, service, "local.", PORT, HOST, ip, *fields
        ], stdin=subprocess.DEVNULL, stdout=log, stderr=log, start_new_session=True)
    (LAB / f"{label}.pid").write_text(f"{proc.pid}\n")
    return proc


def main(ip):
    daap = ["txtvers=1", "Database ID=DAA00000AABB3690", "Machine ID=DAA00000AABB",
            f"Machine Name={NAME}", "mtd-version=0.2.4.2", "iTSh Version=131073", "Version=196610"]
    processes = [register("bonjour", "_daap._tcp", ip, daap)]
    group_path = LAB / "home-sharing-group"
    if group_path.exists():
        # One explicit group. Keep the guest's identity separate from the Mac's library.
        group = str(uuid.UUID(group_path.read_text().strip()))
        client_id = LAB / "lab-id"
        if not client_id.exists():
            client_id.write_text(str(uuid.uuid4()))
        service = f"_home-sharing._tcp,_{group}"
        txt = ["txtvers=1", "dmv=131085", "hQ=100", "MID=0xDAA00000AABB3690",
               "Version=196621", "iTSh Version=196624", "DvSv=3442", "DvTy=iTunes",
               f"Machine Name={NAME}", "OSsi=0x186B3", "iCSV=65540", f"hG={group}",
               "Database ID=DAA00000AABB3690", "Machine ID=DAA00000AABB",
               f"hC={client_id.read_text().strip()}"]
        processes.append(register("home-sharing", service, ip, txt))
    time.sleep(1.5)
    if any(p.poll() is not None for p in processes):
        sys.exit("Bonjour registration failed. Check out/lab logs.")
    if group_path.exists():
        browse = observe("-B", service, "local.")
        if not any("Add" in line and NAME in line for line in browse.splitlines()):
            sys.exit("Lab missing from the configured Home Sharing subtype")
        lookup = observe("-L", NAME, "_home-sharing._tcp", "local.")
        if f"{HOST}:{PORT}" not in lookup or not all(field in lookup for field in txt):
            sys.exit("Home Sharing service target or TXT mismatch")
        print("Home Sharing subtype, target and TXT verified for", NAME)
    if f"{HOST}:{PORT}" not in observe("-L", NAME, "_daap._tcp", "local."):
        sys.exit("DAAP service target mismatch")
    print("DAAP service verified for", NAME)


if __name__ == "__main__":
    main(sys.argv[1])

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FRAMEWORK = Path(__file__).resolve().parents[2] / "UniXNU-fmt2"
GENERATOR = FRAMEWORK / "scripts" / "unixnu" / "devicetree.py"
PAYLOAD = FRAMEWORK / "scripts" / "unixnu" / "payload.py"
BOARD = ROOT / "board.toml"
FIXTURE = ROOT / "tests" / "data" / "enchilada.adt"

TAIL = []


def fail(problems, message):
    problems.append(message)


def check_generator(problems):
    text = GENERATOR.read_text(encoding="utf-8")
    read = "topology = str(options.get('cpu_topology', 'hardware')).lower()"
    if read not in text:
        fail(problems, "devicetree.py does not read payload.adt.cpu_topology, so the key is a note")
    if "if topology not in ('hardware', 'smp'):" not in text:
        fail(problems, "devicetree.py does not refuse a topology other than hardware or smp")
    if "if topology == 'smp':" not in text:
        fail(problems, "devicetree.py has no smp branch")
    smp = text.find("if topology == 'smp':")
    kind = text.find("if 'unixnu,cluster-type' in entry.properties:")
    if smp < 0 or kind < 0 or smp > kind:
        fail(problems, "the smp branch does not come before the cluster-type append")
    elif "elif 'unixnu,cluster-type' in entry.properties:" not in text:
        fail(problems, "the cluster-type append is not the elif of the smp branch")
    if "options = payload.get('adt', {})" not in text:
        fail(problems, "devicetree.py does not take payload.adt from the board")


def check_board(problems):
    import tomllib
    board = tomllib.loads(BOARD.read_text(encoding="utf-8"))
    adt = board.get("payload", {}).get("adt", {})
    value = adt.get("cpu_topology")
    if value != "smp":
        fail(problems, f"board.toml payload.adt.cpu_topology is {value!r}; SWEET is built with NO_ECORE=1 and one logical cluster, so it must be 'smp'")
    for key in ("tool", "cpu_regs", "psci_method", "ipad_identity"):
        if key in adt:
            fail(problems, f"board.toml payload.adt.{key} is a schema-1 key the schema-2 generator never reads")


def check_fixture(problems):
    blob = FIXTURE.read_bytes()
    if b"cluster-type" in blob:
        fail(problems, "tests/data/enchilada.adt carries a cluster-type property; the board asks for one logical cluster")
    if b"cpu7" not in blob:
        fail(problems, "tests/data/enchilada.adt does not carry cpu7")


def check_payload(problems):
    text = PAYLOAD.read_text(encoding="utf-8")
    if "generate(\n            dtb, ctx.board, unique_chip_id=seed" not in text:
        fail(problems, "payload.py does not hand ctx.board to generate()")


def main():
    problems = []
    check_generator(problems)
    check_board(problems)
    check_fixture(problems)
    check_payload(problems)
    if problems:
        for problem in problems:
            print(f"FAIL: {problem}")
        return 1
    print("ok: payload.adt.cpu_topology reaches the schema-2 generator, board.toml asks for one logical "
          "cluster and the ADT fixture carries no cluster-type, so XNU's topology parser sees CLUSTER_TYPE_SMP")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

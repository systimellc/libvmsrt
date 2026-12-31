# Coding standards

The rules libvmsrt is written to, and what checks them. The code is written
by a coder and reviewed by people: the rules are there so that a reviewer can
read it. Comments in the sources name a rule by its number here.

The library is the layer a program on it stands on: it implements the
descriptors, the zones and the block moves that such a program is told to
use. Where a rule is one for those programs, it says so.

## The rules

**1. Language.** C. Code, comments and documentation are in English only.

**2. Comments say why** - the constraint, the failure a line prevents, the
measurement behind a number - and are checked against the code when they are
written and when the code changes. A wrong comment is a fault like a wrong
line of code.

**3. Function headers.** Every function carries a header in this form:

```c
/*
* Function: unlink_free
*
* Description: Takes the free block at b out of zone z's list of free blocks
*              and out of the zone's count of the list's nodes (nfree). The
*              caller has examined the node (fnode_ok): the two links that pass
*              it by are written into its neighbours.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       z          zone *    -               IN/OUT
*       b          char *    -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-05  Bruli       Claude       Header added
*   2026-12-28  Bruli       Claude       Counts the node out (nfree)
*
* Copyright: (C) Bruli, 2026-2027
*
*/
static void unlink_free(zone *z, char *b)
```

The Description and the Change history are written by hand: what the
function does and returns, and a line for every change - the date, the
designer, the coder and what was changed. The history stays at the function,
where a reader sees it, and is not left to the version control system. The
rest is a statement about the code, and a statement about code that is
written by hand is wrong the first time the code changes and the comment
does not. So `standards/tools/fnheader.py` derives it:

- *Parameters*: the type as declared (`struct` left out), `const` or
  `volatile` of what a pointer points to, and the direction. **IN**: the
  function only reads it. **OUT**: the first thing the function does with it
  is to write it. **IN/OUT**: it reads what the caller gave and changes it.
- *Side effects*: what the function changes beyond its parameters and its
  return value - file-scope variables by name, memory of a parameter given
  back, what is written to the system, the process ended - directly and,
  marked "Through ...", by the functions it calls.

The tests are plain C harnesses and carry no headers. (Checked by
`check_headers`, which fails when a header no longer matches its function or
a line of a history lacks one of its four columns.)

**4. and 5. Strings are descriptors, passed by reference.** The public
interface takes `struct dsc$descriptor *` and never an address with a length
beside it. The exceptions are OpenVMS's own: `LIB$MOVC3`, `LIB$MOVC5`,
`OTS$MOVE3` and `OTS$MOVE5` take addresses because they do there. Inside,
the routines that take a descriptor apart work on addresses; that is what
they are for.

**6. Calls into the system.** A length handed to the system is the length of
the memory it is handed; what the system hands back is checked where it is
received.

**7. and 8. Data longer than 65535 bytes is a 64-bit descriptor, and the type
says the form.** `struct dsc$descriptor *` is 32-bit, `struct
dsc64$descriptor *` is 64-bit. No routine finds out by looking into a
descriptor which of the two it was given.

**9. A descriptor is set as a whole**, so that no field holds what the stack
held before.

**10. Memory comes from zones.** The library's own - dynamic strings, zone
control blocks - too. There is no `malloc`.

**11. No C library for memory, strings or text.** No `memcpy`, `memset`,
`strlen`, `printf`, `getenv`. Not in the source, and not in the object: a
compiler turns a loop that stores one byte into `memset`, so such loops go
through `vrt$$fill`. (Checked by `check_calls`.)

**12. Multi-byte values in byte buffers are read and written a byte at a
time**, never through a pointer of a wider type: an unaligned access faults
on some processors and costs a split load on the others.

**13. Lengths are checked where they are used**, and written as a comparison
with what is left (`n > max - len`), so that no sum wraps.

**14. Every status is checked** where the result decides what happens next.

**15. Descriptor parameters are validated.** Every routine that reads a
descriptor checks class, data type, length and pointer, and a dynamic string
against the block it describes.

**16. Safe before fast.**

**17. The normal course of a function has no jumps.** What a function does
when all goes well reads from top to bottom as branches and loops, and it
ends at its end: its result is in a variable, and the one `return` that gives
it back is its last statement. A loop ends by its condition, so there is no
`break` out of a loop and no `continue`. What leaves early is only the path
that is not part of that course - a failure: an argument that cannot be used,
no memory, an error of the system. An answer is not a failure: "not found"
and "nothing to do" are results, and reach the end like any other. No `goto`
leads back.

How far the code is: no source has a `goto` that leads back. The whole rule
holds in `movc.c`, `ots.c`, `descrip.c`, `str.c` and `fatal.c` so far -
`standards.json` lists them, each with the number of early returns a reviewer
has looked at. The other sources still have early returns, `break`s and
`continue`s on their normal paths and are brought to the rule a source at a
time; what is written new is written to the whole rule in every source.
(Checked by `check_jumps`, which also compares this paragraph with the list.)

**18. A call into the operating system is on the list** with its reason:
`calls-linux.txt`, `calls-apple.txt` and `calls-windows.txt` for the core,
`calls-cluster.txt` and `calls-cluster-windows.txt` for what the cluster's
part needs beyond it. Every call is a way in; what the library can do itself
it does not ask the system for. (Checked by `check_calls`.)

**19. Control blocks.** A zone's control block has its own mapping with a
guard page, and a zone is known by its id, never by an address.

**20. A program error is never handled; only data errors are.** An invalid
descriptor or a missing argument ends the process with a report and the call
stack. A fault in a guard page is not caught either. Damage found in a zone
is a status, because the caller can still act on it.

**21. Memory is reached through its descriptor.** This is a rule for the
programs on the library. The library is where an offset meets an address, and
there the checks of rules 13 and 15 stand.

And two more that follow from what the library is:

- **A platform's code stands beside the others'**, in the source that needs
  it, under `_WIN32` and `VRT$APPLE` - not in a file per platform. What
  occurs once stays in one place, also when it is long; a module is made
  where it takes away a copy.
- **A routine is public when it is in `exports/`** and nowhere else.
  (Checked by `check_exports`.)

## Running the checks

They are part of the tests (README, "Tests"). By hand, from the root:

```
python3 -I standards/tools/fnheader.py --config standards.json --check
python3 -I standards/tools/fnheader.py --config standards.json --write
python3 -I standards/test/check_jumps.py --config standards.json
python3 -I standards/test/check_jumps.py --config standards.json --list src/vm_zone.c
python3 -I test/check_projects.py
```

`--write` brings the headers up to date after a change and gives a new
function one, with a first line of history naming the day, `--designer` and
`--coder`. `--list` names every early return, `break` and `continue` of a
source. The settings, with a reason for every exception, are in
`standards.json`.

# Coding standards

libvmsrt is written to the coding standards of the Open Office Online
Server: 22 rules, given at length with their reasons in that project's
README.md, "Coding standards"
(https://github.com/systimellc/Open-Office-Online-Server). The numbers here
are the numbers there. This file says what each rule means inside the
library, which is the layer the others stand on: it implements the
descriptors, the zones and the block moves that a program is told to use.

## The rules

**1. Language.** C. Code, comments and documentation are in English only.

**2. Comments say why** - the constraint, the failure a line prevents, the
measurement behind a number - and are checked against the code when they are
written and when the code changes. A wrong comment is a fault like a wrong
line of code.

**3. Function headers.** Every function carries the header: Function,
Description, Parameters (datatype, const/volatile, Input/Output/Both), Side
effects, Change history (Date, Designer, Coder, What was changed), Copyright.
The history stays at the function, where a reader sees it. Parameters and
side effects are derived from the code by `fnheader.py`; Description and
history are written by hand. The tests are plain C harnesses and carry none.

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

**17. The normal course of a function has no jumps.** It reads from top to
bottom and ends at its end; what leaves early is a failure. No `goto` leads
back. `standards.json` lists the sources held to the whole rule (`movc.c`,
`ots.c`, `descrip.c`, `str.c`, `fatal.c`) with the number of early returns a
reviewer has looked at; what is written new is written to the whole rule in
every source. (Checked by `check_jumps`.)

**18. A call into the operating system is on the list** with its reason:
`calls-linux.txt`, `calls-apple.txt`, `calls-windows.txt`,
`calls-cluster.txt`. Every call is a way in; what the library can do itself it
does not ask the system for. (Checked by `check_calls`.)

**19. Control blocks.** A zone's control block has its own mapping with a
guard page, and a zone is known by its id, never by an address.

**20. A program error is never handled; only data errors are.** An invalid
descriptor or a missing argument ends the process with a report and the call
stack. A fault in a guard page is not caught either. Damage found in a zone
is a status, because the caller can still act on it.

**21. Memory is reached through its descriptor.** This is a rule for the
programs on the library. The library is where an offset meets an address, and
there the checks of rules 13 and 15 stand.

**22. Scripts of pages** - none here.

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
python3 -I test/check_projects.py
```

`--write` brings the headers up to date after a change and gives a new
function one. The settings, with a reason for every exception, are in
`standards.json`.

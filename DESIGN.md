# Design of Terminator

## 1. Overview

Terminator has two parts that talk through pipes:

```
 +----------------------------+            pipes             +--------------------------+
 |  GUI (main thread)         | -- MSG_RUN_LINE, MSG_INPUT -> |  shell of tab 1          |
 |  X11 window, tab bar,      | -- MSG_INTERRUPT, ...        |  (thread or process)     |
 |  line editor, history,     | <- MSG_OUTPUT, MSG_READY --  |  parser, expander, jobs  |
 |  completion                |                               +--------------------------+
 |                            | -- same messages ----------->  shell of tab 2 ...
 +----------------------------+
```

* The GUI is the only code that touches X11.
* A tab's **shell** never knows about X11. It reads messages, runs commands and sends text back.
* **History** is the only state that is shared between the tabs. It is in one shared, locked place (section 4).

Because thread mode and process mode use the same messages, almost all code is shared. The only difference is
`pthread_create()` versus `fork()` in `tabs_create()` (`src/tabs.c`). This is also how both modes are guaranteed to behave the same:
a `cd` in one tab changes only the `cwd` field of that tab's `Shell` structure, Ctrl+C is a message for one tab only, and so on.

## 2. The X11 GUI and the event loop (`src/window.c`)

* `XOpenDisplay`, `XCreateSimpleWindow`, `XDrawString`; every redraw is done in an off-screen `Pixmap` and copied to the window with
  `XCopyArea` (no flicker).
* Every tab has a text buffer (`Tab.lines`, an array of strings, the last one is the line that output is added to).
  `tab_append_text()` handles `\n`, `\r`, `\b`, tabs and skips escape sequences. A redraw wraps the lines to the window width and
  draws the last rows. The line that is being typed (prompt + input) is added to the last line while drawing, so output of
  background jobs can appear above it without damaging what the user types.
* `KeyPress` is turned into characters with `XLookupString`. `XLookupKeysym(event, 0)` gives the key without Shift/Ctrl and,
  together with `ControlMask | ShiftMask | Mod1Mask`, it is looked up in the key binding table (section 8).
* Mouse: tab bar clicks, text selection (stored as screen cells), wheel scrolling. Copy/paste uses the `CLIPBOARD` and `PRIMARY`
  selections: `XSetSelectionOwner`, `SelectionRequest` (we answer with `UTF8_STRING`, `STRING`, `TARGETS`), `XConvertSelection` and
  `SelectionNotify` for pasting.
* **No busy waiting.** The loop is: handle all events that Xlib already has (`XPending`), redraw if needed, `XFlush`, then
  `poll()` on the X11 connection (`ConnectionNumber`) and on the read end of every tab's pipe with an infinite timeout.
  A tab whose pipe reports end of file (its process died) or that sent `MSG_EXIT` is closed; the others continue.

## 3. Thread mode and process mode (`src/tabs.c`)

Every tab has two pipes (`pipe2` with `O_CLOEXEC`): GUI -> shell and shell -> GUI.

| | thread mode (default) | process mode (`useProcess=True`) |
|---|---|---|
| start of a tab | `pthread_create(shell_run)` | `fork()`, the child calls `shell_run` and `_exit` |
| memory | shared; each `Shell` struct is private to its thread | separate address spaces |
| history | shared memory + semaphore | the same |
| close a tab | send `MSG_QUIT`, close both pipes, `pthread_join` | send `MSG_QUIT`, close both pipes, `waitpid` (SIGKILL after 1 s) |
| crash of a tab | the whole program (it is one process) | only that tab: the GUI sees end of file on the pipe, removes the tab and goes on |

Things that must not be process-wide in thread mode are kept per tab:

* the **current directory** is a string in the `Shell`. `chdir()` is never called in a shell thread. Every child calls
  `chdir(shell->cwd)` after `fork()`, and the shell itself resolves paths (`shell_make_absolute`), globs (`glob()` with the directory as a prefix)
  and completes file names relative to that string;
* **shell variables** are an array in the `Shell`. `setenv()` is only called in a child after `fork()`, never in a shell thread;
* children are waited for with `waitpid(-pgid, ...)` (the process group of the job), never `waitpid(-1)`, so a tab never steals the children of another tab.

In process mode the tab process closes every descriptor except its own two pipe ends (so it does not hold the X11 connection or the pipes of other tabs).
When the GUI dies, a tab process reads end of file, kills its jobs and exits.

## 4. History and synchronisation (`src/history.c`)

`History` is one structure in memory created with `mmap(MAP_SHARED | MAP_ANONYMOUS)` before any tab exists, so it is shared by threads and
by forked processes. It is protected by one **process-shared semaphore** (`sem_init(&lock, 1, 1)`); every function locks it for the
whole operation. The entries are a **ring buffer** (`first`, `count`) of `HISTORY_SIZE` = 10000 fixed-size strings, so adding a command is O(1) and the oldest
command falls out automatically.

* `~/.terminator_history` has one command per line (`\n` and `\\` escaped so multi-line commands fit). It is read at start, every new command is appended while
  the lock is held, the file is rewritten when it is 1000 lines too long and once more when Terminator ends.
* The **shell** adds a command when it receives it; the **GUI** reads the history directly for Up/Down and Ctrl+R (the lock makes this safe).
* Ctrl+R (`history_search`): a) newest exact match, b) otherwise the commands whose longest common substring with the term (dynamic programming,
  O(length * length) per entry) is the longest and more than 2 characters, newest first, without duplicates, c) otherwise "No match for search term in history".
* The `history` command formats the last 1000 entries with numbers.

## 5. Parsing and expansion (`src/parser.c`, `src/expander.c`, `src/interpreter.c`)

1. `tokenize()` turns text into tokens: `WORD`, `PIPE`, `AND`, `OR`, `SEMICOLON`, `BACKGROUND`, `NEWLINE`, `REDIRECT`.
   A word keeps its raw text (quotes and `$` still inside). Four small functions (`skip_single_quotes`, `skip_double_quotes`,
   `skip_command_substitution`, `skip_backticks`) know how to skip over quoted text and nested `$( )`, so `"$(echo "a)b")"` is one word.
   If a quote or `$(` is not closed, or the line ends with `\`, the result is `TOKENIZE_INCOMPLETE`.
2. `line_is_incomplete()` (used by the GUI to show the `>` prompt) = incomplete tokens, or a trailing `|`, `&&`, `||`, or an `if` without its `fi`.
   The GUI collects lines in `Tab.pending` until the command is complete and sends it as one message.
3. `interpret()` walks the tokens once. It cuts them into pipelines, handles `&&`/`||` (a flag `skip_next`), and `if/elif/else/fi`
   with a small stack of `IfFrame`. It runs twice: first with `dry_run = 1` (only syntax checks, so a missing `fi` is reported before anything runs), then for real.
   The same code runs typed lines and script files.
4. `expand_word()` is called when a command is about to run (so `$?` and variables are up to date). It processes the raw word from left to right,
   builds the text together with a "quoted" flag for each character, then splits at unquoted white space and expands `*` `?` `[` only for unquoted characters.
   Rules: single quotes are literal; double quotes expand `$` and backticks but do not split; `\` quotes the next character.
   Command substitution calls `run_substitution()`, which runs the inner text in a forked subshell with a pipe, so the innermost substitution always runs first
   (it is expanded when the inner text is itself interpreted).

## 6. Process and job management (`src/executor.c`, `src/jobs.c`)

* **Pipeline** (`run_pipeline`): all words are expanded first; then N-1 pipes are created and N children are forked. Child *i* reads from pipe *i-1* and writes to pipe *i*;
  the first child reads the keyboard pipe (or `/dev/null` in the background), the last child writes to the job output pipe, stderr always goes to the output pipe.
  All children of a pipeline are in one **process group** (`setpgid` in the child and in the parent, to avoid a race).
* **Built-ins that change the shell** (`cd`, `exit`, `fg`, `bg`, `source`, `export`, `jobs`, assignments) run inside the shell when they are the only command and not in the background.
  In a pipeline or in the background a built-in runs in a forked child like any other command.
* **Scripts:** `bash x.sh`, `sh x.sh`, `./x.sh` (executable file with `.sh` or a shell `#!` line) and `bash -c` are run **by the forked child calling the interpreter itself**.
  So they act like a subshell: variables, `cd` and `$1` do not leak into the tab, pipes and redirection around a script work, and Ctrl+C kills the script together with its children
  because the whole subtree is in one process group. `source` runs the file in the shell itself.
* **Job table** (`Shell.jobs`): a `Job` has the process group, the state of every process, the output pipe (read end), the keyboard pipe (write end) and the command text.
* **Waiting** (`service_events`): one function waits with `poll()` for messages from the GUI, for output of any job, or (timeout 20 ms for a foreground job, 100 ms when idle)
  for a child to change state, then calls `waitpid(-pgid, WNOHANG | WUNTRACED)` for each job. The same function is used when the shell is idle, so output of background jobs
  and "Done" messages appear while the user types. When all processes of a job ended the remaining output is read before the job is removed.
* **Foreground job:** `job_wait_foreground()` loops in `service_events()` until the job ends or is stopped. A stopped job gets a number, stays in the table and is announced
  (`[1]+ Stopped sleep 100`); the exit status is 148. `fg` sends `SIGCONT` and waits again, `bg` sends `SIGCONT` and leaves it in the background.
* **Background job:** `cmd &` prints `[n] pid`; when it ends, `[n]+ Done cmd` is printed.

## 7. IPC, `dup2` and redirection

* GUI <-> shell: the framed messages of `src/protocol.c` (type, length, data), one writer per pipe.
* shell <-> children: each job has one output pipe; the child's stdout and stderr are `dup2`-ed to its write end, the shell reads the read end (non-blocking) and forwards it as `MSG_OUTPUT`.
  A foreground job also has a keyboard pipe: what the user types is sent as `MSG_INPUT`, the shell writes it into the pipe, Ctrl+D (`MSG_EOF`) closes it.
* Redirections are applied **in the child, in the order they were written**, after the pipe ends are in place: `open()` the file, `dup2(fd, target)`, `close(fd)`.
  `2>&1` is `dup2(1, 2)`. Because each child opens its own file, background jobs reading one file have independent file offsets.
  If `open()` fails the child prints `terminator: file: No such file or directory` and exits with status 1 without running the command.
* All pipe ends are created with `O_CLOEXEC`, so exec'd programs only see descriptors 0, 1, 2. Children that do not exec (built-ins, scripts) call `close_inherited_fds()`.
  This is important: a stray copy of a write end would stop the reader from ever seeing end of file.
* Command substitution and `multiWatch` use the same mechanism: fork, `dup2` the pipe to stdout, interpret the text, read the pipe.
  Inside a forked subshell (`Shell.is_subshell`) `shell_write()` writes to the real stdout/stderr instead of sending a message, so a script's output follows the pipes around it.

## 8. Signals and key bindings

* The Terminator process ignores `SIGINT`, `SIGQUIT`, `SIGTSTP`, `SIGTTIN`, `SIGTTOU` and `SIGPIPE`, so it never stops. Every child calls `reset_signals()` before exec,
  because ignored signals would stay ignored in the new program.
* Ctrl+C / Ctrl+Z are ordinary `KeyPress` events. The GUI sends `MSG_INTERRUPT` / `MSG_SUSPEND` to the tab; the shell calls `kill(-pgid, SIGINT)` / `kill(-pgid, SIGTSTP)` for the
  foreground job. A flag `interrupted` also stops the rest of a script or an unfinished `$( )`. Other tabs are not touched because every job has its own process group.
* `multiWatch`: every command runs in its own process group; Ctrl+C makes the shell `kill(-pgid, SIGKILL)` all of them and the shell keeps running.
* **Key bindings** (`src/keybindings.c`): a table `action -> (keysym, modifiers)`. Defaults are parsed from strings like `"Ctrl+Shift+C"`. At start `~/.terminatorrc` is read;
  invalid lines (unknown action, unknown key, a plain letter) and conflicts (two actions on one key; the customised one goes back to its default) are collected in a report
  that is shown in the first tab. The `bind` command is handled by the GUI, validates the new key, refuses conflicts and rewrites the file with the customised bindings.

## 9. Tab completion and data structures (`src/editor.c`)

The GUI completes names because it knows the tab's current directory (the shell sends it with `MSG_DIRECTORY` after every command).
The word before the cursor is found by scanning back to white space or `| ; & < > ( )` (a backslash keeps a space inside a word). The directory part is split off,
`opendir/readdir` collects entries that start with the typed text (dot files only if the typed text starts with a dot), and they are sorted with `qsort`.
One match: complete it (escape special characters, `/` for directories, a space for files). More matches: extend to the longest common prefix, print
`1. abc.txt 2. abcd.txt`, and switch to `INPUT_CHOOSE` mode where digits select a name (a number that cannot grow is taken immediately, otherwise Enter confirms).
No match: nothing happens. The rest of the line is never touched.

Data structures: output lines (dynamic array of dynamic strings), input buffer + cursor (flat array), history (ring buffer in shared memory),
tokens (dynamic array), pipeline (array of commands with word and redirection arrays), job table (fixed array of pointers), variables (dynamic array).

## 10. Other design decisions

* Prompt `user@terminator> `, continuation prompt `> `. The echo of a finished command and of its continuation lines stays in the output, like in a real terminal.
* `echo`, `pwd`, `ls`... are external programs (`fork` + `execvp`); only commands that need shell state or are needed by scripts (`[`, `test`, `true`, `false`) are built in.
* The text of a command line is also the job name that `jobs` prints (taken from the source text, so quoting is preserved).
* No pseudo terminal is used (not required). Programs get pipes, so interactive full-screen programs do not work.
* The delay of 20 ms when waiting for a child is a deliberate simplification: a portable `SIGCHLD` wake-up is hard when many tabs are threads of one process.
* Tests: `tests/shell_driver.c` plays the role of the GUI (same messages) so the shell can be tested in both modes without a display; `tests/send_keys.c` sends key events to the real window
  for GUI tests on a virtual X server (`tests/gui_demo.sh`).

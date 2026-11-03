# Terminator

Terminator is a terminal emulator and shell written in C for Linux. It draws its own X11 window
(Xlib only, no toolkit) with tabs, and it has its own shell: pipes, redirection, job control,
history, auto-completion, multi-line input and an interpreter for simple bash scripts. It was written for the
CS69201 Computing Lab term project.

![jobs and multiWatch](screenshots/jobs_and_multiwatch.png)

## Dependencies

* Linux, `gcc`, `make`
* the Xlib development files

```
sudo apt install build-essential libx11-dev
```

For the optional GUI demo: `xvfb` and `imagemagick`.

## Build and run

```
make                         # builds ./terminator
./terminator                 # thread mode (default): every tab is a thread
./terminator useProcess=True # process mode: every tab is a process
make test                    # automatic tests of the shell, no window needed
```

`make` uses `-Wall -Wextra` and links with `-lX11 -pthread`; it builds without warnings.
Both modes behave the same. The only difference is how a tab's shell is started
(`pthread_create` or `fork`).

## Using it

| Key | Action |
|---|---|
| Left / Right | move in the line |
| Ctrl+A / Ctrl+E | start / end of line (Home / End also work) |
| Up / Down | browse history |
| Ctrl+U / Ctrl+K | delete to start / end of line |
| Ctrl+W | delete previous word |
| Ctrl+L | clear the screen |
| Ctrl+D | close the tab (empty line), or end of input for a running program |
| Ctrl+C / Ctrl+Z | stop / suspend the running command |
| Ctrl+R | search the history |
| Tab | complete a file name |
| Ctrl+Shift+C / Ctrl+Shift+V | copy / paste (X11 selections; select text with the mouse, middle click pastes) |
| Ctrl+Shift+T / Ctrl+Shift+W | new tab / close tab |
| Ctrl+PageDown / Ctrl+PageUp, Alt+1..9, mouse | switch tabs |
| Shift+PageUp / Shift+PageDown, mouse wheel | scroll the output |

Click the `+` in the tab bar for a new tab and the `x` of a tab to close it.

### Changing the keys

Every key above (except Enter, Backspace, Delete, Tab, Escape) can be changed:

* inside Terminator: `bind` lists the bindings, `bind line_start Ctrl+B` changes one,
  `bind reset` or `bind reset line_start` goes back to the defaults;
* or by editing `~/.terminatorrc` (see `samples/terminatorrc.example`).

Changes work immediately, are saved in `~/.terminatorrc` and are still there after a restart.
A key that does not exist, a plain letter without Ctrl/Alt, or a key that another action already uses is reported
and the default key is kept.

![completion and bind](screenshots/completion_and_bind.png)

## Features

* **GUI:** Xlib window, text buffer per tab (10000 lines), wrapping, scrolling, selection, ANSI colour codes
  are skipped, tabs keep running in the background. The event loop sleeps in `poll()`.
* **Commands:** external programs (`fork` + `execvp`), built-ins `cd` (also `cd -`, `cd ~`), `exit [n]`, `history [n]`,
  `multiWatch`, `jobs`, `fg`, `bg`, `source`/`.`, `export`, `shift`, `[`/`test`, `true`, `false`, `:`. `$?` is kept.
* **Input:** `\` at the end of a line, quotes over several lines, `$( )` and backticks (nested, multi-line, innermost first),
  `${VAR}`, `${VAR:-default}`, `${#VAR}`, `$((1 + 2 * x))`, `$1 $# $@ $$`, `~`, `*` `?` `[..]` file name patterns,
  `;` `&&` `||` `&`, a `|` or `&&` at the end of a line continues on the next line.
* **Redirection:** `<`, `>`, `>>`, `2>`, `2>>`, `2>&1`, `&>`; a missing input file is reported and the command is not run.
  Every command opens its own files, so background jobs reading the same file do not disturb each other.
* **Pipes:** any number of commands (N commands = N-1 pipes = N processes), together with redirection.
* **multiWatch:** `multiWatch ["cmd1", "cmd2"]` in the exact output format of the assignment, one process and one pipe per
  command, `poll()` on all pipes, commands are started again 2 seconds after they end, Ctrl+C kills them all.
* **Jobs:** Ctrl+C, Ctrl+Z, `cmd &`, `jobs`, `fg %n`, `bg %n`; the signals are sent with `kill()` to the process group of the job.
  A program that reads the keyboard (`cat`, `sort`) gets what you type; Ctrl+D ends its input.
* **History:** last 10000 commands in `~/.terminator_history`, shared by all tabs, `history` shows the last 1000, Ctrl+R search
  with exact match, then longest common substring (longer than 2 characters), then "No match for search term in history".
* **Auto-completion:** one match is completed, several matches are extended to the common prefix and a numbered list is shown;
  names with spaces are escaped, directories get a `/`.
* **Scripts:** `./script.sh`, `bash script.sh`, `sh script.sh`, `bash -c "..."`, `source script.sh` are run by Terminator itself
  (never by `/bin/bash`): comments, variables, `$1 $2 $# $?`, `if / elif / else / fi` (nested), `[ ... ]` tests
  (`-eq -ne -gt -ge -lt -le = != -f -d -e -s -r -w -x -z -n ! -a -o`), pipes, redirection, substitution, `exit [n]`.
  The whole script is checked first: a syntax error such as a missing `fi` is reported and nothing runs.

## Known limitations

* No pseudo terminal: programs that need a real terminal (`vim`, `top`, `less`, ssh password prompts) do not work.
  Output of commands is plain text; colours are removed. Programs that check `isatty()` behave as in a pipe.
* The window font is a plain X11 font: only ASCII can be drawn, other characters appear as `?`.
* Not implemented (not required): loops (`for`, `while`), functions, `case`, here-documents (`<<`), `$(( ))` comparison operators,
  `$@` as separate words inside quotes, aliases.
* `a && b &` puts only the last pipeline in the background.
* In `source`, `exit` ends the sourced file only (bash would close the shell).
* A backslash followed by a newline inside double quotes keeps the newline. This is what the assignment's example shows;
  real bash removes both. Change `KEEP_NEWLINE_AFTER_BACKSLASH_IN_QUOTES` in `src/expander.c` to 0 for the bash behaviour.
* A job that is waiting is noticed by polling every 20 ms (idle tabs every 100 ms). It costs no noticeable CPU.
* In thread mode a crash (segmentation fault) of one tab ends the whole program, as with any threads. In process mode only that tab disappears.

## Folder overview

```
main.c               starts everything
include/             header files
src/window.c         X11 window, drawing, mouse, copy and paste, event loop
src/tabs.c           tabs: thread or process, pipes to the shell, output text buffer
src/editor.c         typing a command: cursor, history browsing, Ctrl+R, Tab completion
src/keybindings.c    default keys, ~/.terminatorrc, the bind command
src/shell.c          the main loop of one tab's shell, variables
src/parser.c         splits a line into words and operators, finds unfinished input
src/expander.c       $VAR, $( ), quotes, ~, file name patterns, arithmetic
src/interpreter.c    if/elif/else/fi, && || ;, syntax check, script files
src/executor.c       fork/exec, pipes, redirection, command substitution
src/jobs.c           job table, waiting, Ctrl+C / Ctrl+Z handling, output forwarding
src/builtins.c       cd, exit, jobs, fg, bg, source, test, ...
src/multiwatch.c     the multiWatch command
src/history.c        history in shared memory + history file
src/protocol.c       the messages between GUI and shell
tests/               test scripts (make test), key sender for GUI tests
samples/             example scripts and an example ~/.terminatorrc
DESIGN.md            design document
```

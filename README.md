# Terminator — Custom Terminal Emulator and AI-Assisted Shell

Terminator is a Linux terminal emulator and custom shell implemented in C using Xlib. It provides an independent X11 interface with tab management, command execution, shell scripting, job control, and an integrated AI-assisted command suggestion system.

The project combines low-level Linux process management, terminal interface development, shell implementation, and local machine-learning models.

The AI assistant translates natural-language requests into Bash command suggestions, evaluates their potential risk, and presents an explanation to help users review commands before execution. **Generated commands are never executed automatically.**

![Terminator](screenshots/terminator.png)
![Terminator](screenshots/terminator_ai.png)

---

## 1. Core Features

### Graphical Terminal and Tabs
- Custom X11 terminal window with a separate text buffer for each tab, supporting up to 10,000 lines, scrolling, text selection, and line wrapping.
- Multiple independent tabs that continue running in the background when inactive.
- GUI event handling using `poll()` to avoid busy-waiting.
- ANSI colour escape sequences are currently skipped rather than rendered.

### Shell and Command Execution
- Executes external programs using `fork()` and `execvp()`.
- Supports built-in commands: `cd` (including `cd -` and `cd ~`), `exit [n]`, `history [n]`, `multiWatch`, `jobs`, `fg`, `bg`, `source` / `.`, `export`, `shift`, `[`, `test`, `true`, `false`, and `:`.
- Maintains the last command's exit status through `$?`.
- Supports command sequences using `;`, `&&`, `||`, and background execution using `&`.

### Input, Expansion and Quoting
- Multi-line commands using trailing `\`, unfinished quotes, and incomplete pipelines or logical operators.
- Single and double quotes spanning multiple lines, with Bash-style expansion inside double quotes.
- Nested and multi-line command substitution using `$(...)` and backticks, evaluated from the innermost substitution outward.
- Variable expansion: `$VAR`, `${VAR}`, `${VAR:-default}`, and `${#VAR}`.
- Special parameters: `$1`, `$#`, `$@`, and `$$`.
- Arithmetic expansion using `$((...))`.
- Home-directory expansion (`~`) and filename pattern matching using `*`, `?`, and `[...]`.

### Pipes and I/O Redirection
- Pipelines of arbitrary length, using one pipe between each pair of commands.
- Input and output redirection: `<`, `>`, `>>`, `2>`, `2>>`, `2>&1`, and `&>`.
- Supports combining pipelines with redirection.
- Reports missing input files without executing the affected command.
- Opens separate file descriptors for commands so concurrent background jobs reading the same file do not interfere with one another.

### Process and Job Control
- Supports foreground and background jobs, including `command &`.
- Handles `Ctrl+C` to terminate a running job and `Ctrl+Z` to suspend it without terminating Terminator.
- Provides `jobs`, `fg %n`, and `bg %n` for job management.
- Sends signals to the job's process group using `kill()`.
- Interactive programs that read standard input, such as `cat` and `sort`, can receive keyboard input; `Ctrl+D` sends EOF.

### multiWatch
- Runs multiple commands concurrently using one process and one pipe per command.
- Monitors all command pipes using `poll()` and displays output as it arrives.
- Automatically restarts each command 2 seconds after it finishes.
- Uses the assignment's required timestamp and separator-based output format.
- `Ctrl+C` terminates all monitored commands while leaving the shell running.

### Command History
- Stores up to 10,000 commands in `~/.terminator_history`, shared across tabs.
- The `history` command displays the most recent 1,000 entries by default.
- `Ctrl+R` searches command history, prioritising an exact match and otherwise using the longest common substring (greater than two characters).
- Displays `No match for search term in history` when no suitable match is found.

### Auto-completion and Keyboard Shortcuts
- Tab completion based on files and directories in the current working directory.
- Completes a unique match or extends multiple matches to their longest common prefix.
- Displays numbered choices when multiple matches remain ambiguous.
- Escapes spaces in filenames and appends `/` to directory completions.
- Supports command-line navigation and editing, including arrow keys, `Ctrl+A`, `Ctrl+E`, `Ctrl+U`, `Ctrl+K`, `Ctrl+W`, and `Ctrl+L`.
- Supports history navigation, `Ctrl+D`, and X11 selection-based copy/paste with `Ctrl+Shift+C` and `Ctrl+Shift+V`.

### Bash Script Interpretation
- Executes scripts through Terminator's own interpreter rather than delegating script execution to `/bin/bash`.
- Supports `./script.sh`, `bash script.sh`, `sh script.sh`, `bash -c "..."`, and `source script.sh`.
- Handles comments, variables, positional arguments, exit status, pipelines, redirection, and command substitution.
- Supports nested `if` / `elif` / `else` / `fi` conditionals.
- Implements `[ ... ]` tests with numeric comparisons, string comparisons, file tests, logical operators, and negation.
- Checks the entire script for syntax errors before execution; malformed scripts, such as those with a missing `fi`, are rejected without running.

### Execution Modes
- **Thread mode (default):** Each tab runs in a separate POSIX thread within one process.
- **Process mode:** Each tab runs in a separate process, with communication between the GUI and tabs through pipes.
- Both modes provide independent shell state per tab and shared command history.

### AI-Assisted Command Suggestions
- Natural-language-to-Bash command generation using a locally hosted Qwen model.
- Random Forest-based command-risk classification.
- Deterministic safety checks for potentially dangerous command patterns.
- SHAP-based feature contribution explanations.
- Structured command suggestions and risk information.
- Human review and approval required before execution.

---

## 2. Overall Architecture

The following diagram illustrates the main components of Terminator and how the graphical interface, shell modules, shared history, and AI assistant communicate with one another.

![Terminator Architecture](screenshots/architecture.png)

---

## 3. Technologies and Implementation

Terminator combines system-level programming, graphical interface development, process management, and machine-learning technologies.

- **Core development:** C, Linux, and POSIX APIs for shell implementation, process creation, command execution, and file operations.
- **Graphical interface:** X11 and Xlib for window management, rendering, keyboard and mouse events, and tab interaction.
- **Concurrency and communication:** POSIX threads, processes, pipes, shared memory, semaphores, `poll()`, and `dup2()` for independent tab execution, synchronisation, and inter-process communication.
- **AI command generation:** Python, PyTorch, Hugging Face Transformers, and Qwen2.5-Coder for local natural-language-to-Bash generation.
- **Risk analysis and explainability:** Scikit-learn, Random Forest, and SHAP for command-risk classification and feature contribution explanations.
- **Dataset and evaluation:** Tellina NL2Bash, NumPy, Pandas, and Bash syntax validation for model training and evaluation.
- **Build and integration:** GCC, GNU Make, cJSON, and JSON Lines for compilation and communication between the C application and Python AI service.

---

## 4. Project Structure and Main Components

The project is organised into separate modules to keep the graphical interface, shell functionality, process management, and AI integration independent and maintainable.

### Graphical Interface

- `main.c` – Application entry point, initialisation, and startup.
- `window.c` – X11 window creation, rendering, text drawing, and event handling.
- `tabs.c` – Tab creation, closing, switching, and shell startup.
- `editor.c` – Command-line editing, cursor movement, history navigation, and auto-completion.
- `keybindings.c` – Keyboard shortcut configuration and handling.

### Shell Processing and Execution

- `shell.c` – Shell lifecycle, command input processing, and GUI communication.
- `parser.c` – Tokenisation and parsing of commands, operators, pipelines, and redirections.
- `expander.c` – Variable, parameter, arithmetic, command, quoting, and filename expansion.
- `interpreter.c` – Shell script interpretation, conditional statements, and syntax checking.
- `executor.c` – External command execution, process creation, pipelines, and I/O redirection.
- `builtins.c` – Built-in command implementation, including `cd`, `history`, `jobs`, and `ai`.
- `jobs.c` – Foreground and background job management, process groups, and signal handling.
- `multiwatch.c` – Concurrent command monitoring, output collection, periodic restarts, and termination.

### Shared State and Communication

- `history.c` – Persistent command history, shared storage, and history search.
- `protocol.c` – Message framing and communication between the GUI and shell instances.
- Shared memory and semaphores – Synchronisation of command history across tabs in both execution modes.

### AI Integration

- `ai_bridge.c` – Communication between the C application and the Python AI service using JSON Lines.
- `terminator_ai/ai.py` – Qwen-based command generation, Random Forest risk classification, deterministic safety checks, and SHAP explanations.

---

## 5. Installation and Dependencies

### System dependencies

```bash
sudo apt update
sudo apt install build-essential gcc make libx11-dev libcjson-dev
```

### Python dependencies

Create and activate a virtual environment:

```bash
python3 -m venv .venv
source .venv/bin/activate
```

Install the AI dependencies:

```bash
pip install -r terminator_ai/requirements.txt
```

The Qwen model is downloaded and cached through Hugging Face when first loaded. A Hugging Face API key is not required for this public model.

---

## 6. Build and Run

Build Terminator from the project root:

```bash
make
```

Start the application in thread mode (default):

```bash
./terminator
```

Start the application in process mode:

```bash
./terminator useProcess=True
```

The two modes provide the same terminal functionality. They differ in how each tab's shell is started:

- Thread mode uses `pthread_create()`.
- Process mode uses `fork()`.

### Using the AI assistant

Inside Terminator, enter:

```bash
ai
```

Then enter a natural-language request when prompted.

The assistant displays:
- Original request.
- Suggested Bash command.
- Predicted and adjusted risk.
- Classifier confidence scores.
- Safety analysis.
- Execution approval status.

The suggested command is displayed for review and is not automatically executed.

---

## 7. Limitations and Future Work

Although Terminator implements a broad range of terminal and shell functionality, some limitations remain. These also provide opportunities for further development.

- **Terminal compatibility:** Terminator currently uses pipes instead of pseudo-terminals (PTYs). Consequently, full-screen interactive applications such as `vim`, `top`, and `less`, as well as programs requiring terminal-based password input, are not supported. Future work could introduce PTY support to improve compatibility with conventional terminal applications.

- **Character rendering:** The current X11 font supports ASCII characters only, so non-ASCII characters may appear incorrectly. Unicode-aware font rendering and improved text handling could extend support to a wider range of languages and symbols.

- **Shell compatibility:** The interpreter implements a useful subset of Bash functionality, but does not yet support advanced features such as loops, functions, `case` statements, and here-documents. These could be added to provide broader shell scripting compatibility.

- **Process isolation:** In thread mode, a crash in one tab can terminate the entire application because all tabs share the same process. The existing process mode provides better isolation, and further improvements could make tab failure handling more robust.

- **AI command generation:** Generated commands may be incomplete or incorrect, particularly for complex or ambiguous requests. Further evaluation and improvements to the generation process could help improve command quality.

- **Risk assessment:** Random Forest classification and deterministic safety checks are advisory mechanisms rather than guarantees of command safety. A larger and more representative dataset, together with improved detection of potentially destructive operations, could strengthen the risk assessment.

- **AI resource requirements:** Running the local language model requires sufficient system memory and, when using CUDA, compatible GPU resources. Optimisation and support for more resource-efficient inference could make the assistant accessible on a wider range of systems.

- **Command review:** The current AI workflow presents generated commands and their risk information for user review without executing them automatically. A more detailed review and approval interface could make this interaction clearer and more convenient.

---

## 8. Conclusion

Terminator demonstrates the design and implementation of a custom Linux terminal emulator and shell using C, X11, and POSIX system interfaces. It brings together graphical terminal management, command parsing and execution, shell scripting, input handling, process control, and inter-process communication within a single application.

The project also explores different approaches to natural-language-to-Bash generation, from semantic similarity and fine-tuning experiments to the integration of a locally hosted Qwen2.5-Coder model. By combining command generation with Random Forest-based risk classification, deterministic safety checks, and SHAP explanations, Terminator extends conventional shell interaction with an AI-assisted command suggestion system.

Particular emphasis was placed on modular design, independent tab execution, shared command history, process synchronisation, and safe handling of generated commands. The implementation provides a practical demonstration of how operating-system concepts, graphical programming, shell design, and machine learning can be integrated into one software system.

Overall, Terminator serves as both a functional terminal application and an exploration of AI-assisted command-line interaction, while leaving scope for further improvements in terminal compatibility, shell functionality, and intelligent command assistance.
use std::env;  // HOME and PATH
use std::fs::{self, OpenOptions}; // dir content. how files opened
use std::io::{self, Write}; // types functionality (write bytes or text). terminal, file, another object with write
use std::path::{Path, PathBuf};  //inspect path components or operate,PathBuf - Similar to String, but specifically designed for filesystem paths,constructing the history file's path.
use std::process::{Command, Stdio}; // functionality to start programs. Controls where a child process gets its input and sends its output.
// rustiles - external crate for terminal input.
use rustyline::completion::{Completer, FilenameCompleter, Pair};  // how completion works,suggest filenakes & directories, one compilation suggestion
use rustyline::error::ReadlineError;  // input error type
use rustyline::highlight::Highlighter;  // Built-in commands  cd, ls, and exit cyan, Other  green
use rustyline::hint::Hinter;  // Helper interface.
use rustyline::validate::Validator;  // is current input  complete
use rustyline::{Editor, Helper};  // Reads terminal commands, manages command history. supports completion and highlighting through a helper.

#[derive(Debug, Clone)]  // Token1 	Value	echp Quoted false
struct Token {
    value: String,
    quoted: bool,  // 1 bool for entire token
}

#[derive(Debug)]  // echo hello > output.txt 2>> errors.txt. rgs: ["echo", "hello"], stdout: Some("output.txt"),stderr: Some("errors.txt"),append_stdout: false,append_stderr: true
struct ParsedCommand {
    args: Vec<String>,  // The first element is the command name. The remaining elements are its arguments. vec!["echo".to_string(),"hello".to_string(),"world".to_string()]
    stdout: Option<String>,  // output filename
    stderr: Option<String>,
    append_stdout: bool,  // >> apppend or Zoverwrite
    append_stderr: bool,  // same for error 2>> or 2>
}

#[derive(Debug, PartialEq)]  // compare values withh == or !=
enum ShellAction {
    Continue,  // accept another command.
    Exit(i32),
}

fn tokenize(line: &str) -> Result<Vec<Token>, String> { // &str = borrows input, don't consume. Separate parameters from return type.
    let mut tokens = Vec::new();  // creates an empty vector
    let mut current_value = String::new();
    let mut current_quoted = false;
    let mut token_has_content = false;  //  important for  ""
    
    let mut chars = line.chars().peekable();  // iterator. peek for > and >>
    let mut in_single = false;  // in ""
    let mut in_double = false;

    while let Some(&c) = chars.peek() {  // are more coming
        if c == '\\' && !in_single {  // Outside single quotes \\ = escape sequence.
            chars.next();  // consume \\
            if let Some(&next_c) = chars.peek() {  // smtng after \\
                current_value.push(next_c);  // escaped character to current token.
                chars.next();  // cosnume
                token_has_content = true;
                current_quoted = true;
            } else {
                return Err("Bruh ending is missing smth".to_string());  // nothing after \\
            }
            continue;
        }

        if c == '\'' && !in_double {
            in_single = !in_single;
            chars.next();  // no "
            current_quoted = true;
            token_has_content = true;
            continue;
        }

        if c == '"' && !in_single {
            in_double = !in_double;
            chars.next();
            current_quoted = true;
            token_has_content = true;
            continue;
        }

        if !in_single && !in_double {  // princess treatment for whitespace and token
            if c.is_whitespace() {
                if token_has_content || !current_value.is_empty() {
                    tokens.push(Token {
                        value: current_value,
                        quoted: current_quoted,
                    });
                    current_value = String::new();  // Reset current token
                    current_quoted = false;
                    token_has_content = false;
                }
                chars.next();  // consume whitespace
                continue;
            }

            if c == '>' {
                if token_has_content || !current_value.is_empty() {
                    tokens.push(Token {
                        value: current_value,
                        quoted: current_quoted,
                    });
                    current_value = String::new();
                    current_quoted = false;
                    token_has_content = false;
                }
                let mut op = String::from(">");  //  guys we have >
                chars.next();
                if let Some(&next_c) = chars.peek() {
                    if next_c == '>' {
                        op.push('>');  // GUYS it's another >
                        chars.next();
                    }
                }
                tokens.push(Token {
                    value: op,
                    quoted: false,
                });
                continue;
            } else if (c == '1' || c == '2') && !token_has_content && current_value.is_empty() {  // differentiate 2> errors.txt and echo 2
                let digit = c;
                chars.next();
                if let Some(&next_c) = chars.peek() {
                    if next_c == '>' {
                        let mut op = String::new();
                        op.push(digit);
                        op.push('>');  // either 1> or 2>
                        chars.next();
                        if let Some(&next_next) = chars.peek() {
                            if next_next == '>' {
                                op.push('>');  // either 1> or 2>
                                chars.next();
                            }
                        }
                        tokens.push(Token {
                            value: op,
                            quoted: false,
                        });
                        continue;
                    } else {  // ordinary
                        current_value.push(digit);
                        token_has_content = true;
                        continue;
                    }
                } else {  // ordinary digit because last
                    current_value.push(digit);
                    token_has_content = true;
                    continue;
                }
            }
        }

        current_value.push(c);
        chars.next();
        token_has_content = true;
    }

    if in_single || in_double {
        return Err("Bruh ending is missing smth".to_string());
    }

    if token_has_content || !current_value.is_empty() {
        tokens.push(Token {
            value: current_value,
            quoted: current_quoted,
        });
    }

    Ok(tokens)
}

fn expand_tilde(token: &str) -> String {
    if token == "~" || token.starts_with("~/") {  // ~ means home director
        if let Ok(home) = env::var("HOME") {
            return token.replacen('~', &home, 1);  // (to replace, with what, max replacements)
        }
    }
    token.to_string()  // expansion unsuccesful
}

fn expand_dot(token: &str) -> String {
    if token == "." {  // path from home to your file directory
        return env::current_dir()
            .map(|p| p.to_string_lossy().to_string())
            .unwrap_or_else(|_| ".".to_string());  // fallback
    } else if token.starts_with("./") {
        if let Ok(cwd) = env::current_dir() {
            let stripped = &token[2..];  // regex start from 3rd char
            return cwd.join(stripped).to_string_lossy().to_string();
        }
    }
    token.to_string()
}

fn wildcard_match(pattern: &str, text: &str) -> bool {
    let p_chars: Vec<char> = pattern.chars().collect();
    let t_chars: Vec<char> = text.chars().collect();
    let mut p_idx = 0;  // characters by index.
    let mut t_idx = 0;  // curent position
    let mut star_idx = None;  // position of the most recently encountered *.
    let mut match_idx = 0;  // position in  filename that  remembered * is currently matching.

    while t_idx < t_chars.len() {
        if p_idx < p_chars.len() && (p_chars[p_idx] == '?' || p_chars[p_idx] == t_chars[t_idx]) {
            p_idx += 1;
            t_idx += 1;
        } else if p_idx < p_chars.len() && p_chars[p_idx] == '*' {
            star_idx = Some(p_idx);
            match_idx = t_idx;
            p_idx += 1;
        } else if let Some(s_idx) = star_idx {
            p_idx = s_idx + 1;
            match_idx += 1;
            t_idx = match_idx;
        } else {
            return false;
        }
    }

    while p_idx < p_chars.len() && p_chars[p_idx] == '*' {  // does remaining pattern consists only of stars.
        p_idx += 1;
    }

    p_idx == p_chars.len()
}

fn expand_wildcards(token: &str) -> Vec<String> {
    let expanded = expand_dot(&expand_tilde(token));

    if !expanded.contains('*') && !expanded.contains('?') {
        return vec![expanded];
    }

    let path = Path::new(&expanded);  // a borrowed Path representation of the expanded string
    let parent = path.parent().unwrap_or_else(|| Path::new("."));
    let pattern = path.file_name().and_then(|s| s.to_str()).unwrap_or("*");  // OsStr into  UTF-8 

    let search_dir = if parent.as_os_str().is_empty() {
        Path::new(".")
    } else {
        parent
    };

    let mut matches = Vec::new();
    if let Ok(entries) = fs::read_dir(search_dir) {
        for entry in entries.flatten() {  // no error entries go forward
            if let Ok(name) = entry.file_name().into_string() {
                if name.starts_with('.') && !pattern.starts_with('.') {  // for hirdden paths ls .*
                    continue;
                }

                if wildcard_match(pattern, &name) {
                    let full_path = if parent == Path::new(".") && !expanded.starts_with("./") {
                        name
                    } else {
                        parent.join(name).to_string_lossy().to_string()
                    };
                    matches.push(full_path);
                }
            }
        }
    }

    if matches.is_empty() {
        vec![expanded]
    } else {
        matches.sort();  // filenames alphabetically.
        matches
    }
}

fn parse_redirections(tokens: Vec<Token>) -> Result<ParsedCommand, String> {  // redirection operators and filenames  not passed as arguments.

    let mut args = Vec::new();
    let mut stdout = None;
    let mut stderr = None;
    let mut append_stdout = false;
    let mut append_stderr = false;

    let mut i = 0;  // no for-loop, operator and filename together
    while i < tokens.len() {
        let t = &tokens[i];
        if !t.quoted && (t.value == ">" || t.value == "1>" || t.value == ">>" || t.value == "1>>" || t.value == "2>" || t.value == "2>>") {  // print "<", not not redirect 
            if i + 1 >= tokens.len() {
                return Err("Bruh where do i redirect?!".to_string());
            }
            let filename_token = &tokens[i + 1];

            if !filename_token.quoted
                && matches!(
                    filename_token.value.as_str(),
                    ">" | "1>" | ">>" | "1>>" | "2>" | "2>>"
                )
            {
                return Err("Bruh recursive redirect".to_string());
            }

            let filename = if filename_token.quoted {  //  "~/output.txt" home directory or text 
                filename_token.value.clone()
            } else {
                expand_dot(&expand_tilde(&filename_token.value))
            };

            match t.value.as_str() {
                ">" | "1>" => {
                    stdout = Some(filename);
                    append_stdout = false;
                }
                ">>" | "1>>" => {
                    stdout = Some(filename);
                    append_stdout = true;
                }
                "2>" => {
                    stderr = Some(filename);
                    append_stderr = false;
                }
                "2>>" => {
                    stderr = Some(filename);
                    append_stderr = true;
                }
                _ => {}  // wildcard
            }
            i += 2;  // move on don't linger
        } else {  // ordinary arguments
            if t.quoted {  // wildcard "*.rs" not expanded
                args.push(t.value.clone());
            } else {
                let expanded = expand_wildcards(&t.value);
                args.extend(expanded);  // no push, maybe many in other collection
            }
            i += 1;
        }
    }

    Ok(ParsedCommand {
        args,
        stdout,
        stderr,
        append_stdout,
        append_stderr,
    })
}

fn execute_builtin(
    cmd: &ParsedCommand,
    stdout: &mut dyn Write,  // &mut= function can write to destination.

    stderr: &mut dyn Write,
) -> Result<(), String> {  // ()= absence of meaningful return value.
    let builtin_name = &cmd.args[0];
    let args = &cmd.args[1..];

    match builtin_name.as_str() {
        "cd" => {  // don't change external child dir
            if args.len() > 1 {  // no multiple directory arguments.
                writeln!(stderr, "Bruh, cd can't be everywhere at same time").map_err(|e| e.to_string())?;
                return Ok(());
            }
            let destination_dir = if args.is_empty() {=
                env::var("HOME").unwrap_or_else(|_| "/".to_string())  // no home?
            } else {
                args[0].clone()
            };
            if let Err(e) = env::set_current_dir(Path::new(&destination_dir)) {
                writeln!(stderr, "cd: {}: {}", destination_dir, e).map_err(|err| err.to_string())?;  // text + newline. ? - error?
            }
        }
        "ls" => {
            let dirs = if args.is_empty() { vec![".".to_string()] } else { args.to_vec() };  // current dir if nothing given
            for (idx, dir) in dirs.iter().enumerate() {
                if dirs.len() > 1 {
                    writeln!(stdout, "{}:", dir).map_err(|err| err.to_string())?; //  heading before listing each one for multiple paths
                }
                match fs::read_dir(dir) {
                    Ok(entries) => {
                        let mut entries_vec: Vec<String> = entries  // dir to str
                            .flatten()  // skip error dirs
                            .filter_map(|e| e.file_name().into_string().ok())  // only success
                            .filter(|name| !name.starts_with('.'))  // remove hidden
                            .collect();
                        entries_vec.sort();
                        for name in entries_vec {
                            write!(stdout, "{}  ", name).map_err(|err| err.to_string())?;
                        }
                        writeln!(stdout).map_err(|err| err.to_string())?;
                    }
                    Err(e) => {
                        writeln!(stderr, "ls: {}: {}", dir, e).map_err(|err| err.to_string())?;
                    }
                }
                if idx + 1 < dirs.len() {  // more dirs?
                    writeln!(stdout).map_err(|err| err.to_string())?;
                }
            }
        }
        _ => {}  // not cd, ls
    }
    Ok(())
}

fn execute_external(cmd: &ParsedCommand) {
    let mut process = Command::new(&cmd.args[0]);
    process.args(&cmd.args[1..]);  // skip executable name

    let open_redir = |path: &str, append: bool| {  // closer= func in var
        OpenOptions::new()
            .write(true)
            .create(true)
            .append(append)  // new data to end
            .truncate(!append) // remove or preserve prev data
            .open(path)
    };

    let same_file = matches!(  // stout and stderr same file?
        (&cmd.stdout, &cmd.stderr),
        (Some(s), Some(e)) if s == e
    );

    if same_file {
        let append = cmd.append_stdout || cmd.append_stderr;
        if let Some(ref path) = cmd.stdout {
            match open_redir(path, append) {
                Ok(file) => {
                    if let Ok(file2) = file.try_clone() {
                        process.stdout(Stdio::from(file));
                        process.stderr(Stdio::from(file2));  // same fil
                    } else {
                        eprintln!("Failed to clone redirect file: {}", path);
                        return;  // get out of rxtrnal
                    }
                }
                Err(e) => {
                    eprintln!("Failed to open redirect file: {}", e);
                    return;
                }
            }
        }
    } else {
        if let Some(ref path) = cmd.stdout {
            match open_redir(path, cmd.append_stdout) {
                Ok(file) => { process.stdout(Stdio::from(file)); }
                Err(e) => {
                    eprintln!("Failed to open stdout redirect file: {}", e);
                    return;
                }
            }
        }
        if let Some(ref path) = cmd.stderr {
            match open_redir(path, cmd.append_stderr) {
                Ok(file) => { process.stderr(Stdio::from(file)); }
                Err(e) => {
                    eprintln!("Failed to open stderr redirect file: {}", e);
                    return;
                }
            }
        }
    }

    match process.status() {  // start external and wait
        Ok(_) => {}  // ignore exit value
        Err(e) => eprintln!("{}: {}", cmd.args[0], e),
    }
}

struct ShellHelper {  // shell to rustyline
    completer: FilenameCompleter,
}

impl ShellHelper {
    fn new() -> Self {  // self=ShellHelper
        Self {
            completer: FilenameCompleter::new(),
        }
    }
}

impl Highlighter for ShellHelper {
    fn highlight<'l>(&self, line: &'l str, _pos: usize) -> std::borrow::Cow<'l, str> {  // '1= returned value borrows input line lifetime
        let trimmed_start = line.trim_start();
        if trimmed_start.is_empty() {
            return std::borrow::Cow::Borrowed(line); // no new str created
        }

        let leading_ws_len = line.len() - trimmed_start.len();  // preserve og whitespaces
        let first_word_end = trimmed_start
            .find(|c: char| c.is_whitespace() || c == '>')
            .unwrap_or(trimmed_start.len());

        let command = &trimmed_start[..first_word_end];  // don't include position
        let rest = &trimmed_start[first_word_end..];

        let colored_command = match command {
            "cd" | "ls" | "exit" => format!("\x1b[1;36m{}\x1b[0m", command), // 0m= reset format
            _ => format!("\x1b[1;32m{}\x1b[0m", command),
        };

        let mut highlighted = String::new();
        highlighted.push_str(&line[..leading_ws_len]);
        highlighted.push_str(&colored_command);
        highlighted.push_str(rest);

        std::borrow::Cow::Owned(highlighted)
    }

    fn highlight_char(&self, _line: &str, _pos: usize, _forced: bool) -> bool {  // _forced=highlighting requested.

        true
    }
}

impl Completer for ShellHelper {
    type Candidate = Pair;

    fn complete(
        &self,
        line: &str,
        pos: usize,
        ctx: &rustyline::Context<'_>, // context=editing session.'_ =lifetime.

    ) -> rustyline::Result<(usize, Vec<Self::Candidate>)> {
        let to_cursor = &line[..pos];
        let word_start = to_cursor
            .rfind(|c: char| c.is_whitespace() || c == '>')  // first char of str
            .map(|idx| idx + 1)
            .unwrap_or(0);  // or 0
        let current_word = &to_cursor[word_start..];

        let mut candidates = Vec::new();
        let mut seen = std::collections::HashSet::new();  // no dublicates

        let is_command_pos = to_cursor[..word_start].trim().is_empty();  // command before str?

        if is_command_pos {
            let builtins = vec!["cd", "ls", "exit"];
            for b in builtins {
                if b.starts_with(current_word) && seen.insert(b.to_string()) {  // already printed
                    candidates.push(Pair {
                        display: b.to_string(),
                        replacement: b.to_string(),
                    });
                }
            }
            if let Ok(path_var) = env::var("PATH") {
                for path_dir in path_var.split(':') {  // differe t for loop each :
                    if let Ok(entries) = fs::read_dir(path_dir) {
                        for entry in entries.flatten() {  // skip errors
                            if let Ok(name) = entry.file_name().into_string() {
                                if name.starts_with(current_word) {
                                    if let Ok(meta) = entry.metadata() {
                                        #[cfg(unix)]
                                        {
                                            use std::os::unix::fs::MetadataExt;
                                            if meta.is_file()
                                                && (meta.mode() & 0o111 != 0)  //  executable bit
                                                && seen.insert(name.clone())  // name to replacement
                                            {
                                                candidates.push(Pair {
                                                    display: name.clone(),
                                                    replacement: name,
                                                });
                                            }
                                        }

                                        #[cfg(not(unix))]  // Arch :(
                                        {
                                            if meta.is_file() && seen.insert(name.clone()) {
                                                candidates.push(Pair {
                                                    display: name.clone(),
                                                    replacement: name,
                                                });
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        let file_comp = self.completer.complete(line, pos, ctx)?;
        for pair in file_comp.1 {
            if current_word.is_empty()
                || pair.replacement.starts_with(current_word)
                || pair.display.starts_with(current_word)
            {
                if seen.insert(pair.replacement.clone()) {
                    candidates.push(pair);
                }
            }
        }

        Ok((word_start, candidates))
    }
}

impl Hinter for ShellHelper {
    type Hint = String;

    fn hint(
        &self,
        _line: &str,
        _pos: usize,
        _ctx: &rustyline::Context<'_>,
    ) -> Option<String> {
        None
    }
}

impl Validator for ShellHelper {}
impl Helper for ShellHelper {}

fn main() -> std::process::ExitCode {
    let helper = ShellHelper::new();
    let mut rl = Editor::new().expect("Failed to initialize Rustyline");  // panic on failure
    rl.set_helper(Some(helper));

    let history_path = env::var("HOME")  // /home/anne/.shell_history or current dir
        .map(|home| PathBuf::from(home).join(".shell_history"))
        .unwrap_or_else(|_| PathBuf::from(".shell_history"));

    let _ = rl.load_history(&history_path);

    println!("Rust Shell (ITS8020) Ready. Type 'exit' to quit.");

    let mut exit_code = 0;

    loop {
        let cwd = env::current_dir()
            .map(|p| p.to_string_lossy().to_string())
            .unwrap_or_else(|_| "?".to_string());

        let prompt = format!("\x1b[1;34m{}\x1b[0m > ", cwd);  //  bold blue current dir and >
        match rl.readline(&prompt) {  //  prompt first
            Ok(line) => {
                let trimmed = line.trim();
                if trimmed.is_empty() {
                    continue;
                }

                let _ = rl.add_history_entry(trimmed);

                let action = match tokenize(trimmed) {
                    Ok(tokens) => {
                        if tokens.is_empty() {
                            ShellAction::Continue
                        } else {
                            match parse_redirections(tokens) {
                                Ok(cmd) => {
                                    if cmd.args.is_empty() {  // just redirect and filename
                                        if let Some(ref path) = cmd.stdout {
                                            if let Err(e) = OpenOptions::new()
                                                .write(true)
                                                .create(true)
                                                .append(cmd.append_stdout)
                                                .truncate(!cmd.append_stdout)
                                                .open(path)
                                            {
                                                eprintln!("Failed to open stdout redirect: {}", e);
                                            }
                                        }
                                        if let Some(ref path) = cmd.stderr {
                                            if let Err(e) = OpenOptions::new()
                                                .write(true)
                                                .create(true)
                                                .append(cmd.append_stderr)
                                                .truncate(!cmd.append_stderr)
                                                .open(path)
                                            {
                                                eprintln!("Failed to open stderr redirect: {}", e);
                                            }
                                        }
                                        ShellAction::Continue
                                    } else if cmd.args[0] == "exit" {  // don't leave main
                                        if cmd.args.len() > 2 {
                                            eprintln!("exit: too many arguments");
                                            ShellAction::Continue
                                        } else if cmd.args.len() == 2 {
                                            match cmd.args[1].parse::<i32>() {
                                                Ok(code) => ShellAction::Exit(code),
                                                Err(_) => {
                                                    eprintln!("exit: numeric argument required");
                                                    ShellAction::Exit(255)  // kill shell
                                                }
                                            }
                                        } else {
                                            ShellAction::Exit(0)
                                        }
                                    } else if cmd.args[0] == "cd" || cmd.args[0] == "ls" {
                                        let stdout_result = match &cmd.stdout {
                                            Some(path) => OpenOptions::new()
                                                .write(true)
                                                .create(true)
                                                .append(cmd.append_stdout)
                                                .truncate(!cmd.append_stdout)
                                                .open(path)
                                                .map(|f| Box::new(f) as Box<dyn Write>),  // Box<T>= own pointer in heap.
                                            None => Ok(Box::new(io::stdout()) as Box<dyn Write>),  // both terminal writer and file writer implement it
                                        };

                                        let stderr_result = match &cmd.stderr {
                                            Some(path) => OpenOptions::new()
                                                .write(true)
                                                .create(true)
                                                .append(cmd.append_stderr)
                                                .truncate(!cmd.append_stderr)
                                                .open(path)
                                                .map(|f| Box::new(f) as Box<dyn Write>),
                                            None => Ok(Box::new(io::stderr()) as Box<dyn Write>),
                                        };

                                        match (stdout_result, stderr_result) {  //  both streams prepared before built-in execution
                                            (Ok(mut stdout_writer), Ok(mut stderr_writer)) => {  // execute_builtin() receives mutable references.
                                                if let Err(e) = execute_builtin(&cmd, &mut stdout_writer, &mut stderr_writer) {
                                                    eprintln!("Builtin error: {}", e);
                                                }
                                                ShellAction::Continue
                                            }
                                            (Err(e), _) => {
                                                eprintln!("Failed to open stdout redirect: {}", e);
                                                ShellAction::Continue
                                            }
                                            (_, Err(e)) => {
                                                eprintln!("Failed to open stderr redirect: {}", e);
                                                ShellAction::Continue
                                            }
                                        }
                                    } else {
                                        execute_external(&cmd);
                                        ShellAction::Continue
                                    }
                                }
                                Err(e) => {
                                    eprintln!("Error: {}", e);
                                    ShellAction::Continue
                                }
                            }
                        }
                    }
                    Err(e) => {
                        eprintln!("Parse error: {}", e);
                        ShellAction::Continue
                    }
                };

                if let ShellAction::Exit(code) = action {
                    exit_code = code;
                    break;  // actual kill
                }
            }
            Err(ReadlineError::Interrupted) => {  // ctrl+c
                println!("^C");
                continue;
            }
            Err(ReadlineError::Eof) => { // ctrl+d on empty input
                println!("exit");
                exit_code = 0;
                break;
            }
            Err(err) => {
                eprintln!("Error: {:?}", err);
                exit_code = 1;
                break;
            }
        }
    }

    let _ = rl.save_history(&history_path);  // /home/anne/.shell_history
    std::process::ExitCode::from(exit_code as u8)
}
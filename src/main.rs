use std::collections::HashMap;
use std::env;
use std::fs::{self, OpenOptions};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

use rustyline::completion::{Completer, FilenameCompleter, Pair};
use rustyline::error::ReadlineError;
use rustyline::highlight::Highlighter;
use rustyline::hint::Hinter;
use rustyline::validate::Validator;
use rustyline::{Editor, Helper};

#[derive(Debug, Clone)]
struct Token {
    value: String,
    quoted: bool,
}

#[derive(Debug, Clone)]
struct ParsedCommand {
    args: Vec<String>,
    stdout: Option<String>,
    stderr: Option<String>,
    append_stdout: bool,
    append_stderr: bool,
}

#[derive(Debug, PartialEq)]
enum ShellAction {
    Continue,
    Exit(i32),
}

/// How a chain link relates to the one before it. `Always` covers both the
/// very first command on a line and anything after a `;`.
#[derive(Debug, Clone, Copy, PartialEq)]
enum Connector {
    Always,
    And, // `&&` -- only runs if the previous pipeline succeeded
    Or,  // `||` -- only runs if the previous pipeline failed
}

/// One `;`/`&&`/`||`-separated link in the chain. `pipeline` holds one or
/// more commands joined by `|`.
#[derive(Debug)]
struct ChainLink {
    pipeline: Vec<ParsedCommand>,
    connector: Connector,
}

fn tokenize(line: &str) -> Result<Vec<Token>, String> {
    let mut tokens = Vec::new();
    let mut current_value = String::new();
    let mut current_quoted = false;
    let mut token_has_content = false;

    let mut chars = line.chars().peekable();
    let mut in_single = false;
    let mut in_double = false;

    while let Some(&c) = chars.peek() {
        if c == '\\' && !in_single {
            chars.next();
            if let Some(&next_c) = chars.peek() {
                current_value.push(next_c);
                chars.next();
                token_has_content = true;
                current_quoted = true;
            } else {
                return Err("Bruh ending is missing smth".to_string());
            }
            continue;
        }

        if c == '\'' && !in_double {
            in_single = !in_single;
            chars.next();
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

        if !in_single && !in_double {
            if c.is_whitespace() {
                if token_has_content || !current_value.is_empty() {
                    tokens.push(Token {
                        value: current_value,
                        quoted: current_quoted,
                    });
                    current_value = String::new();
                    current_quoted = false;
                    token_has_content = false;
                }
                chars.next();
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
                let mut op = String::from(">");
                chars.next();
                if let Some(&next_c) = chars.peek() {
                    if next_c == '>' {
                        op.push('>');
                        chars.next();
                    }
                }
                tokens.push(Token {
                    value: op,
                    quoted: false,
                });
                continue;
            }

            // `;` always separates commands on its own -- no doubled form.
            if c == ';' {
                if token_has_content || !current_value.is_empty() {
                    tokens.push(Token {
                        value: current_value,
                        quoted: current_quoted,
                    });
                    current_value = String::new();
                    current_quoted = false;
                    token_has_content = false;
                }
                tokens.push(Token {
                    value: ";".to_string(),
                    quoted: false,
                });
                chars.next();
                continue;
            }

            // `|` on its own is a pipe; doubled (`||`) is "run on failure".
            if c == '|' {
                if token_has_content || !current_value.is_empty() {
                    tokens.push(Token {
                        value: current_value,
                        quoted: current_quoted,
                    });
                    current_value = String::new();
                    current_quoted = false;
                    token_has_content = false;
                }
                let mut op = String::from("|");
                chars.next();
                if let Some(&next_c) = chars.peek() {
                    if next_c == '|' {
                        op.push('|');
                        chars.next();
                    }
                }
                tokens.push(Token {
                    value: op,
                    quoted: false,
                });
                continue;
            }

            // A lone `&` isn't implemented yet (that's background jobs,
            // a later deadline) -- only the doubled `&&` form is special.
            // Same "tentatively consume, fall back to literal" trick the
            // `1`/`2` redirection check below already uses.
            if c == '&' {
                chars.next();
                if let Some(&next_c) = chars.peek() {
                    if next_c == '&' {
                        if token_has_content || !current_value.is_empty() {
                            tokens.push(Token {
                                value: current_value,
                                quoted: current_quoted,
                            });
                            current_value = String::new();
                            current_quoted = false;
                            token_has_content = false;
                        }
                        chars.next();
                        tokens.push(Token {
                            value: "&&".to_string(),
                            quoted: false,
                        });
                        continue;
                    }
                }
                current_value.push('&');
                token_has_content = true;
                continue;
            }

            if (c == '1' || c == '2') && !token_has_content && current_value.is_empty() {
                let digit = c;
                chars.next();
                if let Some(&next_c) = chars.peek() {
                    if next_c == '>' {
                        let mut op = String::new();
                        op.push(digit);
                        op.push('>');
                        chars.next();
                        if let Some(&next_next) = chars.peek() {
                            if next_next == '>' {
                                op.push('>');
                                chars.next();
                            }
                        }
                        tokens.push(Token {
                            value: op,
                            quoted: false,
                        });
                        continue;
                    } else {
                        current_value.push(digit);
                        token_has_content = true;
                        continue;
                    }
                } else {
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
    if token == "~" || token.starts_with("~/") {
        if let Ok(home) = env::var("HOME") {
            return token.replacen('~', &home, 1);
        }
    }
    token.to_string()
}

fn expand_dot(token: &str) -> String {
    if token == "." {
        return env::current_dir()
            .map(|p| p.to_string_lossy().to_string())
            .unwrap_or_else(|_| ".".to_string());
    } else if token.starts_with("./") {
        if let Ok(cwd) = env::current_dir() {
            let stripped = &token[2..];
            return cwd.join(stripped).to_string_lossy().to_string();
        }
    }
    token.to_string()
}

fn wildcard_match(pattern: &str, text: &str) -> bool {
    let p_chars: Vec<char> = pattern.chars().collect();
    let t_chars: Vec<char> = text.chars().collect();
    let mut char_indx = 0;
    let mut curnt_indx = 0;
    let mut last_tarn_indx = None;
    let mut pos_last_tarn_file_indx = 0;

    while curnt_indx < t_chars.len() {
        if char_indx < p_chars.len()
            && (p_chars[char_indx] == '?' || p_chars[char_indx] == t_chars[curnt_indx])
        {
            char_indx += 1;
            curnt_indx += 1;
        } else if char_indx < p_chars.len() && p_chars[char_indx] == '*' {
            last_tarn_indx = Some(char_indx);
            pos_last_tarn_file_indx = curnt_indx;
            char_indx += 1;
        } else if let Some(s_idx) = last_tarn_indx {
            char_indx = s_idx + 1;
            pos_last_tarn_file_indx += 1;
            curnt_indx = pos_last_tarn_file_indx;
        } else {
            return false;
        }
    }

    while char_indx < p_chars.len() && p_chars[char_indx] == '*' {
        char_indx += 1;
    }

    char_indx == p_chars.len()
}

fn expand_wildcards(token: &str) -> Vec<String> {
    let expanded = expand_dot(&expand_tilde(token));

    if !expanded.contains('*') && !expanded.contains('?') {
        return vec![expanded];
    }

    let path = Path::new(&expanded);
    let parent = path.parent().unwrap_or_else(|| Path::new("."));
    let pattern = path.file_name().and_then(|s| s.to_str()).unwrap_or("*");

    let search_dir = if parent.as_os_str().is_empty() {
        Path::new(".")
    } else {
        parent
    };

    let mut matches = Vec::new();
    if let Ok(entries) = fs::read_dir(search_dir) {
        for entry in entries.flatten() {
            if let Ok(name) = entry.file_name().into_string() {
                if name.starts_with('.') && !pattern.starts_with('.') {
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
        matches.sort();
        matches
    }
}

fn parse_redirections(tokens: Vec<Token>) -> Result<ParsedCommand, String> {
    let mut result = ParsedCommand {
        args: Vec::new(),
        stdout: None,
        stderr: None,
        append_stdout: false,
        append_stderr: false,
    };

    let mut iter = tokens.into_iter();

    while let Some(token) = iter.next() {
        if !token.quoted
            && matches!(
                token.value.as_str(),
                ">" | "1>" | ">>" | "1>>" | "2>" | "2>>"
            )
        {
            let target = iter.next().ok_or("Missing redirection target")?;

            if !target.quoted
                && matches!(
                    target.value.as_str(),
                    ">" | "1>" | ">>" | "1>>" | "2>" | "2>>"
                )
            {
                return Err("Missing redirection target".to_string());
            }

            let filename = if target.quoted {
                target.value
            } else {
                expand_dot(&expand_tilde(&target.value))
            };

            match token.value.as_str() {
                ">" | "1>" => {
                    result.stdout = Some(filename);
                    result.append_stdout = false;
                }
                ">>" | "1>>" => {
                    result.stdout = Some(filename);
                    result.append_stdout = true;
                }
                "2>" => {
                    result.stderr = Some(filename);
                    result.append_stderr = false;
                }
                "2>>" => {
                    result.stderr = Some(filename);
                    result.append_stderr = true;
                }
                _ => unreachable!(),
            }
        } else if token.quoted {
            result.args.push(token.value);
        } else {
            result.args.extend(expand_wildcards(&token.value));
        }
    }

    Ok(result)
}

/// Splits a whole line's tokens into `;`/`&&`/`||`-separated chain links,
/// and each link's tokens into `|`-separated pipeline stages. Each stage's
/// own tokens are handed to `parse_redirections` exactly like a single
/// command was before -- chaining is purely a matter of grouping tokens
/// before the existing per-command parser ever sees them.
fn split_chain(tokens: Vec<Token>) -> Result<Vec<ChainLink>, String> {
    let mut links = Vec::new();
    let mut stage_tokens: Vec<Token> = Vec::new();
    let mut pipeline: Vec<ParsedCommand> = Vec::new();
    let mut connector = Connector::Always;
    let mut awaiting_command = false; // true right after an unresolved `&&`/`||`

    for token in tokens {
        if !token.quoted && token.value == "|" {
            if stage_tokens.is_empty() {
                return Err("Missing command before pipe".to_string());
            }
            pipeline.push(parse_redirections(std::mem::take(&mut stage_tokens))?);
            awaiting_command = false;
            continue;
        }

        if !token.quoted && matches!(token.value.as_str(), ";" | "&&" | "||") {
            if stage_tokens.is_empty() && pipeline.is_empty() {
                if token.value == ";" {
                    // stray leading/duplicate `;` -- harmless, ignore it
                    continue;
                }
                return Err(format!(
                    "syntax error near unexpected token `{}`",
                    token.value
                ));
            }

            if !stage_tokens.is_empty() {
                pipeline.push(parse_redirections(std::mem::take(&mut stage_tokens))?);
            }
            links.push(ChainLink {
                pipeline: std::mem::take(&mut pipeline),
                connector,
            });

            connector = match token.value.as_str() {
                ";" => Connector::Always,
                "&&" => Connector::And,
                "||" => Connector::Or,
                _ => unreachable!(),
            };
            awaiting_command = connector != Connector::Always;
            continue;
        }

        awaiting_command = false;
        stage_tokens.push(token);
    }

    if !stage_tokens.is_empty() {
        pipeline.push(parse_redirections(stage_tokens)?);
    } else if !pipeline.is_empty() {
        return Err("Missing command after pipe".to_string());
    } else if awaiting_command {
        let op = if connector == Connector::And {
            "&&"
        } else {
            "||"
        };
        return Err(format!("syntax error near unexpected token `{}`", op));
    }

    if !pipeline.is_empty() {
        links.push(ChainLink {
            pipeline,
            connector,
        });
    }

    Ok(links)
}

/// If `cmd`'s first word names a defined alias, replaces it with the
/// alias's own (re-tokenized, re-parsed) command, appending whatever extra
/// arguments the user supplied after the alias name. Follows chained
/// aliases (`alias a=b` then `alias b=ls`) up to a small depth limit so a
/// cycle (`alias a=b; alias b=a`) can't loop forever. A redirection given
/// at the call site always wins over one baked into the alias text.
fn expand_alias(
    cmd: ParsedCommand,
    aliases: &HashMap<String, String>,
) -> Result<ParsedCommand, String> {
    let mut current = cmd;

    for _ in 0..10 {
        let Some(name) = current.args.first() else {
            break;
        };
        let Some(expansion_text) = aliases.get(name) else {
            break;
        };

        let alias_tokens = tokenize(expansion_text)?;
        let mut expanded = parse_redirections(alias_tokens)?;

        expanded.args.extend(current.args.into_iter().skip(1));
        if current.stdout.is_some() {
            expanded.stdout = current.stdout;
            expanded.append_stdout = current.append_stdout;
        }
        if current.stderr.is_some() {
            expanded.stderr = current.stderr;
            expanded.append_stderr = current.append_stderr;
        }

        current = expanded;
    }

    Ok(current)
}

fn is_builtin(name: &str) -> bool {
    matches!(name, "cd" | "ls" | "pwd" | "alias")
}

fn execute_builtin(
    cmd: &ParsedCommand,
    stdout: &mut dyn Write,
    stderr: &mut dyn Write,
    aliases: &mut HashMap<String, String>,
) -> Result<bool, String> {
    let builtin_name = &cmd.args[0];
    let args = &cmd.args[1..];

    let ok = match builtin_name.as_str() {
        "cd" => {
            if args.len() > 1 {
                writeln!(stderr, "Bruh, cd can't be everywhere at same time")
                    .map_err(|e| e.to_string())?;
                false
            } else {
                let destination_dir = if args.is_empty() {
                    env::var("HOME").unwrap_or_else(|_| "/".to_string())
                } else {
                    args[0].clone()
                };
                match env::set_current_dir(Path::new(&destination_dir)) {
                    Ok(()) => true,
                    Err(e) => {
                        writeln!(stderr, "cd: {}: {}", destination_dir, e)
                            .map_err(|err| err.to_string())?;
                        false
                    }
                }
            }
        }
        "ls" => {
            let dirs = if args.is_empty() {
                vec![".".to_string()]
            } else {
                args.to_vec()
            };
            let mut all_ok = true;
            for (idx, dir) in dirs.iter().enumerate() {
                if dirs.len() > 1 {
                    writeln!(stdout, "{}:", dir).map_err(|err| err.to_string())?;
                }
                match fs::read_dir(dir) {
                    Ok(entries) => {
                        let mut entries_vec: Vec<String> = entries
                            .flatten()
                            .filter_map(|e| e.file_name().into_string().ok())
                            .filter(|name| !name.starts_with('.'))
                            .collect();
                        entries_vec.sort();
                        for name in &entries_vec {
                            write!(stdout, "{}  ", name).map_err(|err| err.to_string())?;
                        }
                        writeln!(stdout).map_err(|err| err.to_string())?;
                    }
                    Err(e) => {
                        writeln!(stderr, "ls: {}: {}", dir, e).map_err(|err| err.to_string())?;
                        all_ok = false;
                    }
                }
                if idx + 1 < dirs.len() {
                    writeln!(stdout).map_err(|err| err.to_string())?;
                }
            }
            all_ok
        }
        "pwd" => match env::current_dir() {
            Ok(path) => {
                writeln!(stdout, "{}", path.display()).map_err(|err| err.to_string())?;
                true
            }
            Err(e) => {
                writeln!(stderr, "pwd: {}", e).map_err(|err| err.to_string())?;
                false
            }
        },
        "alias" => {
            if args.is_empty() {
                let mut names: Vec<&String> = aliases.keys().collect();
                names.sort();
                for name in names {
                    writeln!(stdout, "alias {}='{}'", name, aliases[name])
                        .map_err(|err| err.to_string())?;
                }
                true
            } else {
                let mut ok = true;
                for arg in args {
                    if let Some((name, value)) = arg.split_once('=') {
                        aliases.insert(name.to_string(), value.to_string());
                    } else if let Some(value) = aliases.get(arg) {
                        writeln!(stdout, "alias {}='{}'", arg, value)
                            .map_err(|err| err.to_string())?;
                    } else {
                        writeln!(stderr, "alias: {}: not found", arg)
                            .map_err(|err| err.to_string())?;
                        ok = false;
                    }
                }
                ok
            }
        }
        _ => true,
    };

    Ok(ok)
}

/// Runs a builtin as one stage of a (possibly multi-stage) pipeline.
/// `want_capture` says whether this stage's stdout should be captured into
/// memory to feed the next stage, instead of going to the terminal or a
/// redirect file. stderr is never captured into a pipe -- same as a real
/// shell, `|` only ever connects stdout to the next stage's stdin.
fn run_builtin_stage(
    cmd: &ParsedCommand,
    aliases: &mut HashMap<String, String>,
    want_capture: bool,
) -> (bool, Vec<u8>) {
    let mut stderr_file;
    let mut real_stderr = io::stderr();
    let stderr_writer: &mut dyn Write = match &cmd.stderr {
        Some(path) => {
            match OpenOptions::new()
                .write(true)
                .create(true)
                .append(cmd.append_stderr)
                .truncate(!cmd.append_stderr)
                .open(path)
            {
                Ok(f) => {
                    stderr_file = f;
                    &mut stderr_file
                }
                Err(e) => {
                    eprintln!("Failed to open stderr redirect: {}", e);
                    return (false, Vec::new());
                }
            }
        }
        None => &mut real_stderr,
    };

    if want_capture {
        let mut buffer: Vec<u8> = Vec::new();
        let ok = match execute_builtin(cmd, &mut buffer, stderr_writer, aliases) {
            Ok(ok) => ok,
            Err(e) => {
                eprintln!("Builtin error: {}", e);
                false
            }
        };
        (ok, buffer)
    } else {
        let mut stdout_file;
        let mut real_stdout = io::stdout();
        let stdout_writer: &mut dyn Write = match &cmd.stdout {
            Some(path) => {
                match OpenOptions::new()
                    .write(true)
                    .create(true)
                    .append(cmd.append_stdout)
                    .truncate(!cmd.append_stdout)
                    .open(path)
                {
                    Ok(f) => {
                        stdout_file = f;
                        &mut stdout_file
                    }
                    Err(e) => {
                        eprintln!("Failed to open stdout redirect: {}", e);
                        return (false, Vec::new());
                    }
                }
            }
            None => &mut real_stdout,
        };
        let ok = match execute_builtin(cmd, stdout_writer, stderr_writer, aliases) {
            Ok(ok) => ok,
            Err(e) => {
                eprintln!("Builtin error: {}", e);
                false
            }
        };
        (ok, Vec::new())
    }
}

/// Runs an external program as one stage of a (possibly multi-stage)
/// pipeline. `input` is `None` only for the very first stage (which then
/// inherits the shell's own stdin, same as today); every later stage
/// always gets `Some(bytes)` -- possibly empty -- rather than ever falling
/// back to the terminal, matching how a real pipe behaves.
///
/// Limitation: each stage's entire output is buffered in memory before the
/// next stage starts, rather than streaming through real OS pipes. Fine
/// for ordinary test-sized data; a producer that never stops (`yes | head`)
/// would hang rather than being cut short.
fn run_external_stage(
    cmd: &ParsedCommand,
    input: Option<&[u8]>,
    want_capture: bool,
) -> (bool, Vec<u8>) {
    let mut process = Command::new(&cmd.args[0]);
    process.args(&cmd.args[1..]);

    if input.is_some() {
        process.stdin(Stdio::piped());
    }

    let open_redir = |path: &str, append: bool| {
        OpenOptions::new()
            .write(true)
            .create(true)
            .append(append)
            .truncate(!append)
            .open(path)
    };

    let same_file = matches!(
        (&cmd.stdout, &cmd.stderr),
        (Some(s), Some(e)) if s == e
    );

    if same_file {
        let append = cmd.append_stdout || cmd.append_stderr;
        if let Some(path) = &cmd.stdout {
            match open_redir(path, append) {
                Ok(file) => match file.try_clone() {
                    Ok(file2) => {
                        process.stdout(Stdio::from(file));
                        process.stderr(Stdio::from(file2));
                    }
                    Err(_) => {
                        eprintln!("Failed to clone redirect file: {}", path);
                        return (false, Vec::new());
                    }
                },
                Err(e) => {
                    eprintln!("Failed to open redirect file: {}", e);
                    return (false, Vec::new());
                }
            }
        }
    } else {
        match &cmd.stdout {
            Some(path) => match open_redir(path, cmd.append_stdout) {
                Ok(file) => {
                    process.stdout(Stdio::from(file));
                }
                Err(e) => {
                    eprintln!("Failed to open stdout redirect file: {}", e);
                    return (false, Vec::new());
                }
            },
            None => {
                if want_capture {
                    process.stdout(Stdio::piped());
                }
            }
        }
        if let Some(path) = &cmd.stderr {
            match open_redir(path, cmd.append_stderr) {
                Ok(file) => {
                    process.stderr(Stdio::from(file));
                }
                Err(e) => {
                    eprintln!("Failed to open stderr redirect file: {}", e);
                    return (false, Vec::new());
                }
            }
        }
    }

    let mut child = match process.spawn() {
        Ok(child) => child,
        Err(e) => {
            eprintln!("{}: {}", cmd.args[0], e);
            return (false, Vec::new());
        }
    };

    if let Some(bytes) = input {
        if let Some(mut child_stdin) = child.stdin.take() {
            let _ = child_stdin.write_all(bytes);
            // `child_stdin` is dropped here, closing it and signalling EOF
            // to the child -- otherwise a program reading all of stdin
            // would wait forever.
        }
    }

    let mut captured = Vec::new();
    if want_capture && cmd.stdout.is_none() {
        if let Some(mut child_stdout) = child.stdout.take() {
            let _ = child_stdout.read_to_end(&mut captured);
        }
    }

    match child.wait() {
        Ok(status) => (status.success(), captured),
        Err(e) => {
            eprintln!("{}: {}", cmd.args[0], e);
            (false, captured)
        }
    }
}

fn apply_bare_redirection(cmd: &ParsedCommand) {
    if let Some(path) = &cmd.stdout {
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
    if let Some(path) = &cmd.stderr {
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
}

fn exit_action(cmd: &ParsedCommand) -> ShellAction {
    if cmd.args.len() > 2 {
        eprintln!("exit: too many arguments");
        ShellAction::Continue
    } else if cmd.args.len() == 2 {
        match cmd.args[1].parse::<i32>() {
            Ok(code) => ShellAction::Exit(code),
            Err(_) => {
                eprintln!("exit: numeric argument required");
                ShellAction::Exit(255)
            }
        }
    } else {
        ShellAction::Exit(0)
    }
}

/// Runs one pipeline (one or more `ParsedCommand`s joined by `|`), feeding
/// each stage's captured stdout to the next stage's stdin. Returns the
/// shell action to take and whether the *last* stage succeeded -- a real
/// shell (without `pipefail`) reports a pipeline's status as its final
/// command's status, and that's what `&&`/`||` after this pipeline look at.
fn run_pipeline(
    pipeline: Vec<ParsedCommand>,
    aliases: &mut HashMap<String, String>,
) -> (ShellAction, bool) {
    let single_stage = pipeline.len() == 1;
    let last_index = pipeline.len().saturating_sub(1);
    let mut input: Option<Vec<u8>> = None;
    let mut last_ok = true;

    for (idx, cmd) in pipeline.into_iter().enumerate() {
        let cmd = match expand_alias(cmd, aliases) {
            Ok(cmd) => cmd,
            Err(e) => {
                eprintln!("Error: {}", e);
                return (ShellAction::Continue, false);
            }
        };

        if cmd.args.is_empty() {
            apply_bare_redirection(&cmd);
            last_ok = true;
            input = Some(Vec::new());
            continue;
        }

        if single_stage && cmd.args[0] == "exit" {
            return (exit_action(&cmd), last_ok);
        }

        let is_last = idx == last_index;
        let want_capture = !is_last && cmd.stdout.is_none();

        let (ok, output) = if is_builtin(&cmd.args[0]) {
            run_builtin_stage(&cmd, aliases, want_capture)
        } else {
            run_external_stage(&cmd, input.as_deref(), want_capture)
        };

        last_ok = ok;
        input = Some(if want_capture { output } else { Vec::new() });
    }

    (ShellAction::Continue, last_ok)
}

/// Runs every link in order, honoring `;`/`&&`/`||` between them, and
/// returns the action the REPL loop should take afterward.
fn run_chain(links: Vec<ChainLink>, aliases: &mut HashMap<String, String>) -> ShellAction {
    let mut last_ok = true;

    for link in links {
        let should_run = match link.connector {
            Connector::Always => true,
            Connector::And => last_ok,
            Connector::Or => !last_ok,
        };

        if !should_run {
            continue;
        }

        let (action, ok) = run_pipeline(link.pipeline, aliases);
        last_ok = ok;

        if action != ShellAction::Continue {
            return action;
        }
    }

    ShellAction::Continue
}

struct ShellHelper {
    completer: FilenameCompleter,
}

impl ShellHelper {
    fn new() -> Self {
        Self {
            completer: FilenameCompleter::new(),
        }
    }
}

impl Highlighter for ShellHelper {
    fn highlight<'l>(&self, line: &'l str, _pos: usize) -> std::borrow::Cow<'l, str> {
        let trimmed_start = line.trim_start();
        if trimmed_start.is_empty() {
            return std::borrow::Cow::Borrowed(line);
        }

        let leading_ws_len = line.len() - trimmed_start.len();
        let first_word_end = trimmed_start
            .find(|c: char| c.is_whitespace() || c == '>')
            .unwrap_or(trimmed_start.len());

        let command = &trimmed_start[..first_word_end];
        let rest = &trimmed_start[first_word_end..];

        let colored_command = match command {
            "cd" | "ls" | "exit" | "pwd" | "alias" => format!("\x1b[1;36m{}\x1b[0m", command),
            _ => format!("\x1b[1;32m{}\x1b[0m", command),
        };

        let mut highlighted = String::new();
        highlighted.push_str(&line[..leading_ws_len]);
        highlighted.push_str(&colored_command);
        highlighted.push_str(rest);

        std::borrow::Cow::Owned(highlighted)
    }

    fn highlight_char(&self, _line: &str, _pos: usize, _forced: bool) -> bool {
        true
    }
}

impl Completer for ShellHelper {
    type Candidate = Pair;

    fn complete(
        &self,
        line: &str,
        pos: usize,
        ctx: &rustyline::Context<'_>,
    ) -> rustyline::Result<(usize, Vec<Self::Candidate>)> {
        let to_cursor = &line[..pos];
        let word_start = to_cursor
            .rfind(|c: char| c.is_whitespace() || c == '>')
            .map(|idx| idx + 1)
            .unwrap_or(0);
        let current_word = &to_cursor[word_start..];

        let mut candidates = Vec::new();
        let mut seen = std::collections::HashSet::new();

        let is_command_pos = to_cursor[..word_start].trim().is_empty();

        if is_command_pos {
            let builtins = vec!["cd", "ls", "exit", "pwd", "alias"];
            for b in builtins {
                if b.starts_with(current_word) && seen.insert(b.to_string()) {
                    candidates.push(Pair {
                        display: b.to_string(),
                        replacement: b.to_string(),
                    });
                }
            }
            if let Ok(path_var) = env::var("PATH") {
                for path_dir in path_var.split(':') {
                    if let Ok(entries) = fs::read_dir(path_dir) {
                        for entry in entries.flatten() {
                            if let Ok(name) = entry.file_name().into_string() {
                                if name.starts_with(current_word) {
                                    if let Ok(meta) = entry.metadata() {
                                        #[cfg(unix)]
                                        {
                                            use std::os::unix::fs::MetadataExt;
                                            if meta.is_file()
                                                && (meta.mode() & 0o111 != 0)
                                                && seen.insert(name.clone())
                                            {
                                                candidates.push(Pair {
                                                    display: name.clone(),
                                                    replacement: name,
                                                });
                                            }
                                        }

                                        #[cfg(not(unix))]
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

    fn hint(&self, _line: &str, _pos: usize, _ctx: &rustyline::Context<'_>) -> Option<String> {
        None
    }
}

impl Validator for ShellHelper {}
impl Helper for ShellHelper {}

fn main() -> std::process::ExitCode {
    let helper = ShellHelper::new();
    let mut rl = Editor::new().expect("Failed to initialize Rustyline");
    rl.set_helper(Some(helper));

    let history_path = env::var("HOME")
        .map(|home| PathBuf::from(home).join(".shell_history"))
        .unwrap_or_else(|_| PathBuf::from(".shell_history"));

    let _ = rl.load_history(&history_path);

    println!("Rust Shell (ITS8020) Ready. Type 'exit' to quit.");

    let mut aliases: HashMap<String, String> = HashMap::new();
    let exit_code;

    loop {
        let cwd = env::current_dir()
            .map(|p| p.to_string_lossy().to_string())
            .unwrap_or_else(|_| "?".to_string());

        let prompt = format!("\x1b[1;34m{}\x1b[0m > ", cwd);
        match rl.readline(&prompt) {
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
                            match split_chain(tokens) {
                                Ok(links) => run_chain(links, &mut aliases),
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
                    break;
                }
            }
            Err(ReadlineError::Interrupted) => {
                println!("^C");
                continue;
            }
            Err(ReadlineError::Eof) => {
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

    let _ = rl.save_history(&history_path);
    std::process::ExitCode::from(exit_code as u8)
}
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
use pest::Parser;
use pest_derive::Parser;

// Keep the grammar in main.rs: no separate .pest file is required.
#[derive(Parser)]
#[grammar_inline = r#"
WHITESPACE = _{ " " | "\t" | "\r" | "\n" }
line = { SOI ~ (operator | word)* ~ EOI }
operator = { "1>>" | "2>>" | "1>" | "2>" | ">>" | ">" | "&&" | "||" | "|" | ";" | "&" }
word = ${ (double_quoted | single_quoted | escaped | bare)+ }
double_quoted = { "\"" ~ ("\\" ~ ANY | !"\"" ~ ANY)* ~ "\"" }
single_quoted = { "'" ~ (!"'" ~ ANY)* ~ "'" }
escaped = { "\\" ~ ANY }
bare = { !(WHITESPACE | "\"" | "'" | "\\" | ">" | "|" | ";" | "&") ~ ANY }
"#]
struct ShellParser;

// A private-use marker protects dollar signs that appeared in single quotes
// or were escaped. It is restored after variable expansion.
const LITERAL_DOLLAR: char = '\u{E000}';

#[derive(Debug, Clone)]
struct Token {
    value: String,
    quoted: bool,
    expand_vars: bool,
}

#[derive(Debug, Clone)]
struct ParsedCommand {
    args: Vec<String>,
    // Metadata is kept alongside args until execution, because variables
    // must be expanded after earlier commands in a chain have run.
    arg_expand: Vec<bool>,
    arg_quoted: Vec<bool>,
    stdout: Option<String>,
    stderr: Option<String>,
    stdout_expand: bool,
    stderr_expand: bool,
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
    background: bool,
}

fn tokenize(line: &str) -> Result<Vec<Token>, String> {
    let parsed = ShellParser::parse(Rule::line, line)
        .map_err(|error| format!("{}", error))?;
    let mut tokens = Vec::new();

    for pair in parsed {
        if pair.as_rule() != Rule::line { continue; }
        for item in pair.into_inner() {
            match item.as_rule() {
                Rule::operator => tokens.push(Token {
                    value: item.as_str().to_string(), quoted: false, expand_vars: false,
                }),
                Rule::word => {
                    let mut value = String::new();
                    let mut quoted = false;
                    let mut expand_vars = false;
                    for part in item.into_inner() {
                        match part.as_rule() {
                            Rule::bare => {
                                value.push_str(part.as_str());
                                expand_vars = true;
                            }
                            Rule::single_quoted => {
                                let raw = part.as_str();
                                let inner = &raw[1..raw.len()-1];
                                value.extend(inner.chars().map(|c| if c == '$' { LITERAL_DOLLAR } else { c }));
                                quoted = true;
                            }
                            Rule::double_quoted => {
                                let raw = part.as_str();
                                value.push_str(&unescape_double_quoted(&raw[1..raw.len()-1]));
                                quoted = true;
                                expand_vars = true;
                            }
                            Rule::escaped => {
                                let mut chars = part.as_str().chars();
                                let _slash = chars.next();
                                if let Some(c) = chars.next() {
                                    value.push(if c == '$' { LITERAL_DOLLAR } else { c });
                                }
                                quoted = true;
                            }
                            _ => {}
                        }
                    }
                    tokens.push(Token { value, quoted, expand_vars });
                }
                _ => {}
            }
        }
    }
    Ok(tokens)
}

fn unescape_double_quoted(input: &str) -> String {
    let mut out = String::new();
    let mut chars = input.chars();
    while let Some(c) = chars.next() {
        if c == '\\' {
            match chars.next() {
                Some('"') => out.push('"'),
                Some('\\') => out.push('\\'),
                Some('$') => out.push(LITERAL_DOLLAR),
                Some(other) => { out.push('\\'); out.push(other); }
                None => out.push('\\'),
            }
        } else { out.push(c); }
    }
    out
}

fn expand_variables(input: &str, variables: &HashMap<String, String>) -> String {
    let chars: Vec<char> = input.chars().collect();
    let mut out = String::new();
    let mut i = 0;
    while i < chars.len() {
        if chars[i] == LITERAL_DOLLAR {
            out.push('$');
            i += 1;
            continue;
        }
        if chars[i] != '$' {
            out.push(chars[i]);
            i += 1;
            continue;
        }
        i += 1;
        if i >= chars.len() { out.push('$'); break; }
        let name;
        if chars[i] == '{' {
            i += 1;
            let start = i;
            while i < chars.len() && chars[i] != '}' { i += 1; }
            if i == chars.len() {
                out.push_str("${");
                out.extend(chars[start..].iter());
                break;
            }
            name = chars[start..i].iter().collect::<String>();
            i += 1;
        } else if chars[i].is_ascii_alphabetic() || chars[i] == '_' {
            let start = i;
            while i < chars.len() && (chars[i].is_ascii_alphanumeric() || chars[i] == '_') { i += 1; }
            name = chars[start..i].iter().collect::<String>();
        } else if chars[i].is_ascii_digit() {
            // Positional parameters are not implemented; preserve $ followed by digit.
            out.push('$');
            out.push(chars[i]);
            i += 1;
            continue;
        } else {
            out.push('$');
            continue;
        }
        if let Some(value) = variables.get(&name) {
            out.push_str(value);
        } else if let Ok(value) = env::var(&name) {
            out.push_str(&value);
        }
    }
    out
}

fn parse_assignment(arg: &str) -> Option<(&str, &str)> {
    let (name, value) = arg.split_once('=')?;
    let mut chars = name.chars();
    let first = chars.next()?;
    if !(first.is_ascii_alphabetic() || first == '_') { return None; }
    if !chars.all(|c| c.is_ascii_alphanumeric() || c == '_') { return None; }
    Some((name, value))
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
        args: Vec::new(), arg_expand: Vec::new(), arg_quoted: Vec::new(),
        stdout: None, stderr: None, stdout_expand: false, stderr_expand: false,
        append_stdout: false, append_stderr: false,
    };
    let mut iter = tokens.into_iter();
    while let Some(token) = iter.next() {
        if !token.quoted && matches!(token.value.as_str(), ">" | "1>" | ">>" | "1>>" | "2>" | "2>>") {
            let target = iter.next().ok_or("Missing redirection target")?;
            if !target.quoted && matches!(target.value.as_str(), ">" | "1>" | ">>" | "1>>" | "2>" | "2>>" | "|" | ";" | "&&" | "||") {
                return Err("Missing redirection target".to_string());
            }
            let filename = target.value;
            match token.value.as_str() {
                ">" | "1>" => { result.stdout = Some(filename); result.stdout_expand = target.expand_vars; result.append_stdout = false; }
                ">>" | "1>>" => { result.stdout = Some(filename); result.stdout_expand = target.expand_vars; result.append_stdout = true; }
                "2>" => { result.stderr = Some(filename); result.stderr_expand = target.expand_vars; result.append_stderr = false; }
                "2>>" => { result.stderr = Some(filename); result.stderr_expand = target.expand_vars; result.append_stderr = true; }
                _ => unreachable!(),
            }
        } else {
            result.args.push(token.value);
            result.arg_expand.push(token.expand_vars);
            result.arg_quoted.push(token.quoted);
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
    let mut background = false;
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

        if !token.quoted && matches!(token.value.as_str(), ";" | "&&" | "||" | "&") {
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
                background: token.value == "&",
            });

            // `&` applies only to the command immediately before it.
            background = false;
            connector = match token.value.as_str() {
                ";" => Connector::Always,
                "&&" => Connector::And,
                "||" => Connector::Or,
                "&" => Connector::Always,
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
            background,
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

        expanded.args.extend(current.args.iter().skip(1).cloned());
        expanded.arg_expand.extend(current.arg_expand.iter().skip(1).copied());
        expanded.arg_quoted.extend(current.arg_quoted.iter().skip(1).copied());
        if current.stdout.is_some() {
            expanded.stdout = current.stdout.clone();
            expanded.stdout_expand = current.stdout_expand;
            expanded.append_stdout = current.append_stdout;
        }
        if current.stderr.is_some() {
            expanded.stderr = current.stderr.clone();
            expanded.stderr_expand = current.stderr_expand;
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
    variables: &mut HashMap<String, String>,
) -> (ShellAction, bool) {
    let single_stage = pipeline.len() == 1;
    let last_index = pipeline.len().saturating_sub(1);
    let mut input: Option<Vec<u8>> = None;
    let mut last_ok = true;

    for (idx, cmd) in pipeline.into_iter().enumerate() {
        let mut cmd = match expand_alias(cmd, aliases) {
            Ok(cmd) => cmd,
            Err(e) => {
                eprintln!("Error: {}", e);
                return (ShellAction::Continue, false);
            }
        };

        // Expand each argument at execution time so assignments earlier in
        // the same command chain are visible (e.g. X=ok; echo $X).
        for index in 0..cmd.args.len() {
            if cmd.arg_expand.get(index).copied().unwrap_or(false) {
                cmd.args[index] = expand_variables(&cmd.args[index], variables);
            } else {
                cmd.args[index] = cmd.args[index].replace(LITERAL_DOLLAR, "$" );
            }
        }

        // Assignment-only commands update the shell-local variable table.
        if !cmd.args.is_empty() && cmd.args.iter().all(|arg| parse_assignment(arg).is_some()) {
            for arg in &cmd.args {
                if let Some((name, value)) = parse_assignment(arg) {
                    // The argument was already expanded according to its quote
                    // metadata above. Do not expand it a second time: that would
                    // incorrectly expand dollars protected by single quotes.
                    variables.insert(name.to_string(), value.to_string());
                }
            }
            last_ok = true;
            input = Some(Vec::new());
            continue;
        }

        // Variable expansion precedes tilde and wildcard expansion.
        if let Some(path) = &mut cmd.stdout {
            if cmd.stdout_expand { *path = expand_variables(path, variables); }
            else { *path = path.replace(LITERAL_DOLLAR, "$" ); }
            *path = expand_dot(&expand_tilde(path));
        }
        if let Some(path) = &mut cmd.stderr {
            if cmd.stderr_expand { *path = expand_variables(path, variables); }
            else { *path = path.replace(LITERAL_DOLLAR, "$" ); }
            *path = expand_dot(&expand_tilde(path));
        }
        let mut expanded_args = Vec::new();
        for (index, arg) in cmd.args.iter().enumerate() {
            if !cmd.arg_quoted.get(index).copied().unwrap_or(false) {
                expanded_args.extend(expand_wildcards(arg));
            } else {
                expanded_args.push(arg.clone());
            }
        }
        cmd.args = expanded_args;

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

fn shell_quote(value: &str) -> String {
    format!("'{}'", value.replace('\'', "'\\''"))
}

/// Starts a background link without waiting for it. Background pipelines are
/// launched as a child shell so the same parser and pipeline executor handle
/// their stages; standalone external commands are spawned directly.
fn spawn_background(
    pipeline: Vec<ParsedCommand>,
    aliases: &HashMap<String, String>,
    variables: &HashMap<String, String>,
) -> bool {
    if pipeline.is_empty() { return true; }
    let mut expanded = Vec::new();
    for mut cmd in pipeline {
        let Ok(alias_cmd) = expand_alias(cmd, aliases) else { return false; };
        cmd = alias_cmd;
        for i in 0..cmd.args.len() {
            if cmd.arg_expand.get(i).copied().unwrap_or(false) {
                cmd.args[i] = expand_variables(&cmd.args[i], variables);
            } else {
                cmd.args[i] = cmd.args[i].replace(LITERAL_DOLLAR, "$" );
            }
        }
        let mut args = Vec::new();
        for (i, arg) in cmd.args.iter().enumerate() {
            if !cmd.arg_quoted.get(i).copied().unwrap_or(false) {
                args.extend(expand_wildcards(arg));
            } else { args.push(arg.clone()); }
        }
        cmd.args = args;
        if let Some(path) = &mut cmd.stdout {
            if cmd.stdout_expand { *path = expand_variables(path, variables); }
            *path = expand_dot(&expand_tilde(path));
        }
        if let Some(path) = &mut cmd.stderr {
            if cmd.stderr_expand { *path = expand_variables(path, variables); }
            *path = expand_dot(&expand_tilde(path));
        }
        expanded.push(cmd);
    }

    if expanded.len() == 1 && !expanded[0].args.is_empty() && !is_builtin(&expanded[0].args[0]) {
        let cmd = &expanded[0];
        let mut process = Command::new(&cmd.args[0]);
        process.args(&cmd.args[1..]).stdin(Stdio::null());
        let open = |path: &str, append: bool| OpenOptions::new().write(true).create(true)
            .append(append).truncate(!append).open(path);
        if let Some(path) = &cmd.stdout {
            match open(path, cmd.append_stdout) { Ok(f) => { process.stdout(Stdio::from(f)); }, Err(e) => { eprintln!("background stdout redirect: {e}"); return false; } }
        }
        if let Some(path) = &cmd.stderr {
            match open(path, cmd.append_stderr) { Ok(f) => { process.stderr(Stdio::from(f)); }, Err(e) => { eprintln!("background stderr redirect: {e}"); return false; } }
        }
        return match process.spawn() { Ok(_child) => true, Err(e) => { eprintln!("{}: {e}", cmd.args[0]); false } };
    }

    // Reconstruct a quoted command for the child shell. This also supports
    // background builtins and pipelines while keeping the parent responsive.
    let mut script_parts = Vec::new();
    for cmd in &expanded {
        let mut words = cmd.args.iter().map(|s| shell_quote(s)).collect::<Vec<_>>();
        if let Some(path) = &cmd.stdout { words.push(format!("{} {}", if cmd.append_stdout { ">>" } else { ">" }, shell_quote(path))); }
        if let Some(path) = &cmd.stderr { words.push(format!("{} {}", if cmd.append_stderr { "2>>" } else { "2>" }, shell_quote(path))); }
        script_parts.push(words.join(" "));
    }
    let script = script_parts.join(" | ");
    match env::current_exe().ok().map(|exe| Command::new(exe).arg("-c").arg(script).spawn()) {
        Some(Ok(_child)) => true,
        Some(Err(e)) => { eprintln!("background process: {e}"); false },
        None => false,
    }
}

/// Runs every link in order, honoring `;`/`&&`/`||` between them, and
/// returns the action the REPL loop should take afterward.
fn run_chain(
    links: Vec<ChainLink>,
    aliases: &mut HashMap<String, String>,
    variables: &mut HashMap<String, String>,
) -> ShellAction {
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

        if link.background {
            last_ok = spawn_background(link.pipeline, aliases, variables);
            continue;
        }
        let (action, ok) = run_pipeline(link.pipeline, aliases, variables);
        last_ok = ok;

        if action != ShellAction::Continue {
            return action;
        }
    }

    ShellAction::Continue
}


/// Non-interactive entry point used by integration tests and scripts:
/// `rust-shell -c "pwd && ls"`.
///
/// It calls the same tokenizer, parser, builtins, expansion and execution
/// functions as the interactive REPL.
fn run_command_string(command: &str) -> i32 {
    let mut aliases: HashMap<String, String> = HashMap::new();
    let mut variables: HashMap<String, String> = HashMap::new();

    let tokens = match tokenize(command) {
        Ok(tokens) => tokens,
        Err(error) => {
            eprintln!("Parse error: {}", error);
            return 2;
        }
    };

    let links = match split_chain(tokens) {
        Ok(links) => links,
        Err(error) => {
            eprintln!("Error: {}", error);
            return 2;
        }
    };

    match run_chain(links, &mut aliases, &mut variables) {
        ShellAction::Continue => 0,
        ShellAction::Exit(code) => code,
    }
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


/// Run the black-box integration suite from this same source file.
///
/// Usage:
///   cargo build
///   ./target/debug/rust-shell --test
///   SHELL_BIN=/path/to/other-shell ./target/debug/rust-shell --test
///
/// The test runner only uses the Rust standard library. Every test starts a
/// separate process, so it tests the compiled executable rather than calling
/// shell implementation functions directly.
fn run_integration_tests() -> i32 {
    use std::time::{SystemTime, UNIX_EPOCH};

    struct TestEnv {
        root: PathBuf,
        work: PathBuf,
        home: PathBuf,
        binary: PathBuf,
    }

    impl TestEnv {
        fn new(binary: PathBuf, index: usize) -> io::Result<Self> {
            let nonce = SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap_or_default()
                .as_nanos();
            let root = env::temp_dir().join(format!(
                "rust-shell-test-{}-{}-{}",
                std::process::id(), index, nonce
            ));
            let work = root.join("work");
            let home = root.join("home");
            fs::create_dir_all(&work)?;
            fs::create_dir_all(&home)?;
            Ok(Self { root, work, home, binary })
        }

        fn run(&self, command: &str) -> io::Result<std::process::Output> {
            Command::new(&self.binary)
                .arg("-c")
                .arg(command)
                .current_dir(&self.work)
                .env("HOME", &self.home)
                .output()
        }

        fn cleanup(&self) {
            let _ = fs::remove_dir_all(&self.root);
        }
    }

    let requested_binary = env::var_os("SHELL_BIN")
        .map(PathBuf::from)
        .unwrap_or_else(|| {
            env::current_exe().unwrap_or_else(|_| PathBuf::from("./rust-shell"))
        });

    // Canonicalize before creating per-test working directories. This also
    // makes relative SHELL_BIN paths work when child processes change cwd.
    let binary = match fs::canonicalize(&requested_binary) {
        Ok(path) if path.is_file() => path,
        _ => {
            eprintln!("Test binary does not exist: {}", requested_binary.display());
            eprintln!("Build first, or set SHELL_BIN=/path/to/compiled-shell");
            return 2;
        }
    };

    println!("Testing compiled shell binary: {}", binary.display());

    let mut passed = 0usize;
    let mut failed = 0usize;

    for index in 1..=15 {
        let env = match TestEnv::new(binary.clone(), index) {
            Ok(env) => env,
            Err(error) => {
                eprintln!("Could not create test directory: {}", error);
                return 2;
            }
        };

        let result: Result<(), String> = (|| {
            let check = |command: &str| -> Result<std::process::Output, String> {
                env.run(command).map_err(|e| format!("failed to start shell: {}", e))
            };
            let output_text = |output: &std::process::Output| {
                String::from_utf8_lossy(&output.stdout).to_string()
            };

            match index {
                1 => {
                    let out = check("pwd")?;
                    if !out.status.success() || output_text(&out).trim() != env.work.to_string_lossy() {
                        return Err(format!("pwd output/status incorrect: {:?}, {}", out.status, output_text(&out)));
                    }
                }
                2 => {
                    fs::create_dir(env.work.join("child")).map_err(|e| e.to_string())?;
                    let out = check("cd child && pwd")?;
                    if !out.status.success() || output_text(&out).trim() != env.work.join("child").to_string_lossy() {
                        return Err(format!("cd/chaining failed: {}", output_text(&out)));
                    }
                }
                3 => {
                    let out = check("cd && pwd")?;
                    if !out.status.success() || output_text(&out).trim() != env.home.to_string_lossy() {
                        return Err(format!("cd to HOME failed: {}", output_text(&out)));
                    }
                }
                4 => {
                    fs::write(env.work.join("zeta.txt"), "z").map_err(|e| e.to_string())?;
                    fs::write(env.work.join("alpha.txt"), "a").map_err(|e| e.to_string())?;
                    fs::write(env.work.join(".hidden"), "h").map_err(|e| e.to_string())?;
                    let out = check("ls")?;
                    let stdout = output_text(&out);
                    let names: Vec<&str> = stdout.split_whitespace().collect();
                    if !out.status.success() || names != ["alpha.txt", "zeta.txt"] || stdout.contains(".hidden") {
                        return Err(format!("ls output incorrect: {}", stdout));
                    }
                }
                5 => {
                    fs::write(env.work.join("one.txt"), "1").map_err(|e| e.to_string())?;
                    fs::write(env.work.join("two.txt"), "2").map_err(|e| e.to_string())?;
                    let out = check("alias ll='ls'; ll")?;
                    let stdout = output_text(&out);
                    let names: Vec<&str> = stdout.split_whitespace().collect();
                    if !out.status.success() || names != ["one.txt", "two.txt"] {
                        return Err(format!("alias expansion failed: {}", stdout));
                    }
                }
                6 => {
                    let out = check("alias short='pwd'; alias")?;
                    let stdout = output_text(&out);
                    if !out.status.success() || !stdout.contains("alias short='pwd'") {
                        return Err(format!("alias listing failed: {}", stdout));
                    }
                }
                7 => {
                    let out = check("printf 'hello world\\n' | tr 'a-z' 'A-Z'")?;
                    if !out.status.success() || output_text(&out) != "HELLO WORLD\n" {
                        return Err(format!("external pipeline failed: {}", output_text(&out)));
                    }
                }
                8 => {
                    fs::write(env.work.join("a"), "").map_err(|e| e.to_string())?;
                    fs::write(env.work.join("b"), "").map_err(|e| e.to_string())?;
                    let out = check("ls | wc -l")?;
                    let count = output_text(&out).trim().parse::<usize>().unwrap_or(0);
                    if !out.status.success() || count != 2 {
                        return Err(format!("builtin-to-external pipeline failed: {}", output_text(&out)));
                    }
                }
                9 => {
                    fs::write(env.work.join("first.log"), "").map_err(|e| e.to_string())?;
                    fs::write(env.work.join("second.log"), "").map_err(|e| e.to_string())?;
                    fs::write(env.work.join("ignored.txt"), "").map_err(|e| e.to_string())?;
                    let out = check("printf '%s\\n' *.log")?;
                    let stdout = output_text(&out);
                    let lines: Vec<&str> = stdout.lines().collect();
                    if !out.status.success() || lines != ["first.log", "second.log"] {
                        return Err(format!("wildcard expansion failed: {}", stdout));
                    }
                }
                10 => {
                    fs::write(env.home.join("marker.txt"), "home").map_err(|e| e.to_string())?;
                    let expansion = check("printf '%s\\n' ~/marker.txt")?;
                    let expected = env.home.join("marker.txt").to_string_lossy().to_string();
                    if !expansion.status.success() || output_text(&expansion).trim() != expected {
                        return Err(format!("tilde expansion failed: {}", output_text(&expansion)));
                    }
                    let chain = check("printf A; printf B && printf C; false && printf X || printf D")?;
                    if !chain.status.success() || output_text(&chain) != "ABCD" {
                        return Err(format!("command chaining failed: {}", output_text(&chain)));
                    }
                }
                11 => {
                    let out = check("NAME=world; printf 'hello %s\\n' $NAME")?;
                    if output_text(&out) != "hello world\n" {
                        return Err(format!("unquoted variable expansion failed: {}", output_text(&out)));
                    }
                }
                12 => {
                    let out = check("NAME=hello; OTHER=$NAME; printf '%s\\n' ${OTHER}")?;
                    if output_text(&out) != "hello\n" {
                        return Err(format!("chained variable assignment failed: {}", output_text(&out)));
                    }
                }
                13 => {
                    let out = check("NAME=world; printf '%s\\n' '$NAME'")?;
                    if output_text(&out) != "$NAME\n" {
                        return Err(format!("single-quoted variable should remain literal: {}", output_text(&out)));
                    }
                }
                14 => {
                    let out = check("NAME=world; printf '%s\\n' \"$NAME\"")?;
                    if output_text(&out) != "world\n" {
                        return Err(format!("double-quoted variable expansion failed: {}", output_text(&out)));
                    }
                }
                15 => {
                    let started = std::time::Instant::now();
                    let out = check("sh -c 'sleep 0.2; printf done' > background.out 2> background.err &")?;
                    if !out.status.success() || started.elapsed() > std::time::Duration::from_millis(150) {
                        return Err(format!("background command blocked the shell: {:?}", started.elapsed()));
                    }
                    let result = env.work.join("background.out");
                    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(3);
                    loop {
                        if fs::read_to_string(&result).map(|s| s == "done").unwrap_or(false) { break; }
                        if std::time::Instant::now() >= deadline {
                            return Err("background child did not finish and write its output".into());
                        }
                        std::thread::sleep(std::time::Duration::from_millis(20));
                    }
                }
                _ => unreachable!(),
            }
            Ok(())
        })();

        env.cleanup();
        match result {
            Ok(()) => {
                passed += 1;
                println!("[PASS] integration test {}", index);
            }
            Err(error) => {
                failed += 1;
                println!("[FAIL] integration test {}: {}", index, error);
            }
        }
    }

    println!("\nIntegration tests: {} passed, {} failed", passed, failed);
    if failed == 0 { 0 } else { 1 }
}

fn main() -> std::process::ExitCode {
    // `-c` provides a prompt-free mode for scripts and black-box tests.
    let mut cli_args = env::args().skip(1);
    if let Some(flag) = cli_args.next() {
        if flag == "--test" {
            return std::process::ExitCode::from(run_integration_tests() as u8);
        }
        if flag == "-c" {
            let Some(command) = cli_args.next() else {
                eprintln!("usage: {} -c COMMAND", env::args().next().unwrap_or_else(|| "rust-shell".into()));
                return std::process::ExitCode::from(2);
            };
            return std::process::ExitCode::from(run_command_string(&command) as u8);
        }
    }

    let helper = ShellHelper::new();
    let mut rl = Editor::new().expect("Failed to initialize Rustyline");
    rl.set_helper(Some(helper));

    let history_path = env::var("HOME")
        .map(|home| PathBuf::from(home).join(".shell_history"))
        .unwrap_or_else(|_| PathBuf::from(".shell_history"));

    let _ = rl.load_history(&history_path);

    println!("Rust Shell (ITS8020) Ready. Type 'exit' to quit.");

    let mut aliases: HashMap<String, String> = HashMap::new();
    let mut variables: HashMap<String, String> = HashMap::new();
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
                                Ok(links) => run_chain(links, &mut aliases, &mut variables),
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
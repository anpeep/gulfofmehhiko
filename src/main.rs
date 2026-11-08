
use std::env;
use std::fs;
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::process::Command;

fn main() {
    loop {
        print!("shell> ");
        io::stdout().flush().unwrap();

        let mut input = String::new();

        match io::stdin().read_line(&mut input) {
            Ok(0) => break,
            Ok(_) => {}
            Err(error) => {
                eprintln!("Error reading input: {error}");
                continue;
            }
        }

        let input = input.trim();

        if input.is_empty() {
            continue;
        }

        let mut parts = input.split_whitespace();
        let command = parts.next().unwrap_or("");
        let arguments: Vec<&str> = parts.collect();

        match command {
            "cd" => {
                let path = arguments.first().copied().unwrap_or("~");
                let expanded = expand_path(path);
                cd(&expanded);
            }
            "ls" => ls(),
            "exit" => break,
            _ => run_external(command, &arguments),
        }
    }
}

fn cd(path: &str) {
    if let Err(error) = env::set_current_dir(path) {
        eprintln!("cd: {error}");
    }
}

fn ls() {
    match fs::read_dir(".") {
        Ok(entries) => {
            for entry in entries {
                match entry {
                    Ok(entry) => {
                        println!("{}", entry.file_name().to_string_lossy());
                    }
                    Err(error) => eprintln!("ls: {error}"),
                }
            }
        }
        Err(error) => eprintln!("ls: {error}"),
    }
}

fn expand_path(argument: &str) -> String {
    if argument == "." {
        return env::current_dir()
            .unwrap_or_else(|_| PathBuf::from("."))
            .to_string_lossy()
            .into_owned();
    }

    if argument == "~" {
        return env::var("HOME").unwrap_or_else(|_| "~".to_string());
    }

    if let Some(rest) = argument.strip_prefix("~/") {
        if let Ok(home) = env::var("HOME") {
            return format!("{home}/{rest}");
        }
    }

    argument.to_string()
}

fn wildcard_matches(pattern: &str, text: &str) -> bool {
    let pattern = pattern.as_bytes();
    let text = text.as_bytes();

    let (mut p, mut t) = (0, 0);
    let (mut star, mut retry) = (None, 0);

    while t < text.len() {
        if p < pattern.len() && pattern[p] == text[t] {
            p += 1;
            t += 1;
        } else if p < pattern.len() && pattern[p] == b'*' {
            star = Some(p);
            p += 1;
            retry = t;
        } else if let Some(star_pos) = star {
            p = star_pos + 1;
            retry += 1;
            t = retry;
        } else {
            return false;
        }
    }

    while p < pattern.len() && pattern[p] == b'*' {
        p += 1;
    }

    p == pattern.len()
}

fn expand_argument(argument: &str) -> Vec<String> {
    let expanded = expand_path(argument);

    if !expanded.contains('*') {
        return vec![expanded];
    }

    let path = Path::new(&expanded);
    let parent = path.parent().unwrap_or(Path::new("."));

    let parent = if parent.as_os_str().is_empty() {
        Path::new(".")
    } else {
        parent
    };

    let Some(pattern) = path.file_name().and_then(|name| name.to_str()) else {
        return vec![expanded];
    };

    let mut matches = Vec::new();

    match fs::read_dir(parent) {
        Ok(entries) => {
            for entry in entries.flatten() {
                let name = entry.file_name();
                let name = name.to_string_lossy();

                if wildcard_matches(pattern, &name) {
                    let full_path = if parent == Path::new(".") {
                        name.into_owned()
                    } else {
                        parent.join(name.as_ref())
                            .to_string_lossy()
                            .into_owned()
                    };

                    matches.push(full_path);
                }
            }
        }
        Err(error) => {
            eprintln!("wildcard expansion: {error}");
        }
    }

    if matches.is_empty() {
        vec![expanded]
    } else {
        matches.sort();
        matches
    }
}

fn run_external(command: &str, arguments: &[&str]) {
    let expanded_arguments: Vec<String> = arguments
        .iter()
        .flat_map(|argument| expand_argument(argument))
        .collect();

    match Command::new(command)
        .args(&expanded_arguments)
        .status()
    {
        Ok(status) => {
            if !status.success() {
                eprintln!("Command exited with status: {status}");
            }
        }
        Err(error) => {
            eprintln!("{command}: {error}");
        }
    }
}

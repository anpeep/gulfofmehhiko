//! Integration tests for the shell's `cd`, `ls`, `pwd`, and `alias`
//! builtins (plus the `&&`/`||` chaining they now support).
//!
//! These don't import the shell as a library (it's a binary crate, not
//! one) -- instead each test spawns the actual compiled executable as a
//! subprocess, feeds it a short script on stdin exactly like a person
//! typing at the prompt, and checks what came back on stdout/stderr. That
//! makes them true end-to-end integration tests: if `main.rs` changes
//! internally but the shell still behaves the same from the outside,
//! these tests keep passing unchanged.
//!
//! No extra crates are used -- just `std::process::Command` -- since the
//! assignment only allows `rustyline` as a dependency for the shell itself.

use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, Output, Stdio};
use std::sync::atomic::{AtomicU32, Ordering};

/// A fresh, empty directory this one test can do whatever it wants in
/// without touching the real filesystem or any other test. Dropping it
/// removes the directory, so cleanup happens automatically even if an
/// assertion panics partway through a test.
struct TempDir(PathBuf);

impl TempDir {
    fn new(label: &str) -> Self {
        static COUNTER: AtomicU32 = AtomicU32::new(0);
        let unique = COUNTER.fetch_add(1, Ordering::Relaxed);
        let path = std::env::temp_dir().join(format!(
            "shell_test_{label}_{}_{unique}",
            std::process::id()
        ));
        fs::create_dir_all(&path).expect("failed to create temp dir for test");
        Self(path)
    }

    fn path(&self) -> &Path {
        &self.0
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

/// Runs the shell in `dir` with `HOME` set to `home`, feeds it `script`
/// (one command per line) on stdin, and returns what it printed.
fn run_shell(dir: &Path, home: &Path, script: &str) -> Output {
    let bin = env!("CARGO_BIN_EXE_shell");

    let mut child = Command::new(bin)
        .current_dir(dir)
        .env("HOME", home)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("failed to start the shell binary -- did `cargo build` succeed?");

    {
        use std::io::Write;
        let mut stdin = child.stdin.take().expect("child stdin was not piped");
        stdin
            .write_all(script.as_bytes())
            .expect("failed to write script to the shell's stdin");
        // `stdin` is dropped here, closing it -- the shell sees EOF after
        // the last line, same as a real terminal session ending with Ctrl+D.
    }

    child
        .wait_with_output()
        .expect("failed to read the shell's output")
}

fn stdout_of(output: &Output) -> String {
    String::from_utf8_lossy(&output.stdout).to_string()
}

fn stderr_of(output: &Output) -> String {
    String::from_utf8_lossy(&output.stderr).to_string()
}

// ---------------------------------------------------------------- cd ----

#[test]
fn cd_into_existing_subdir_changes_directory() {
    let dir = TempDir::new("cd_subdir");
    fs::create_dir(dir.path().join("sub")).unwrap();

    let out = run_shell(dir.path(), dir.path(), "cd sub\npwd\nexit\n");

    let expected = dir.path().join("sub");
    assert!(
        stdout_of(&out).contains(&expected.to_string_lossy().to_string()),
        "expected pwd to show {:?}, got stdout: {}",
        expected,
        stdout_of(&out)
    );
}

#[test]
fn cd_with_no_args_goes_home() {
    let dir = TempDir::new("cd_home");
    let home = TempDir::new("cd_home_target");

    let out = run_shell(dir.path(), home.path(), "cd\npwd\nexit\n");

    assert!(
        stdout_of(&out).contains(&home.path().to_string_lossy().to_string()),
        "expected bare `cd` to land in HOME ({:?}), got stdout: {}",
        home.path(),
        stdout_of(&out)
    );
}

#[test]
fn cd_into_nonexistent_dir_errors_and_stays_put() {
    let dir = TempDir::new("cd_missing");

    let out = run_shell(dir.path(), dir.path(), "cd does_not_exist\npwd\nexit\n");

    assert!(
        stderr_of(&out).contains("cd:"),
        "expected a `cd:` error on stderr, got: {}",
        stderr_of(&out)
    );
    assert!(
        stdout_of(&out).contains(&dir.path().to_string_lossy().to_string()),
        "a failed cd should leave the directory unchanged, got stdout: {}",
        stdout_of(&out)
    );
}

#[test]
fn cd_with_too_many_args_errors_and_stays_put() {
    let dir = TempDir::new("cd_too_many");
    fs::create_dir(dir.path().join("a")).unwrap();
    fs::create_dir(dir.path().join("b")).unwrap();

    let out = run_shell(dir.path(), dir.path(), "cd a b\npwd\nexit\n");

    assert!(
        stderr_of(&out).contains("Bruh"),
        "expected the too-many-args cd message, got stderr: {}",
        stderr_of(&out)
    );
    assert!(
        stdout_of(&out).contains(&dir.path().to_string_lossy().to_string()),
        "a rejected cd should leave the directory unchanged, got stdout: {}",
        stdout_of(&out)
    );
}

// --------------------------------------------------------------- pwd ----

#[test]
fn pwd_reflects_the_shells_current_directory() {
    let dir = TempDir::new("pwd_reflects");
    fs::create_dir(dir.path().join("inner")).unwrap();

    let out = run_shell(dir.path(), dir.path(), "pwd\ncd inner\npwd\nexit\n");

    let stdout = stdout_of(&out);
    let lines: Vec<&str> = stdout.lines().collect();
    let before = dir.path().to_string_lossy().to_string();
    let after = dir.path().join("inner").to_string_lossy().to_string();

    assert!(
        lines.iter().any(|l| l == &before),
        "expected the first pwd to print {before:?}, got: {lines:?}"
    );
    assert!(
        lines.iter().any(|l| l == &after),
        "expected the second pwd (after cd) to print {after:?}, got: {lines:?}"
    );
}

// ---------------------------------------------------------------- ls ----

#[test]
fn ls_with_no_args_lists_current_directory() {
    let dir = TempDir::new("ls_lists");
    fs::write(dir.path().join("one.txt"), b"").unwrap();
    fs::write(dir.path().join("two.txt"), b"").unwrap();

    let out = run_shell(dir.path(), dir.path(), "ls\nexit\n");

    let stdout = stdout_of(&out);
    assert!(stdout.contains("one.txt"), "ls output was: {stdout}");
    assert!(stdout.contains("two.txt"), "ls output was: {stdout}");
}

#[test]
fn ls_on_nonexistent_dir_errors_to_stderr() {
    let dir = TempDir::new("ls_missing");

    let out = run_shell(dir.path(), dir.path(), "ls nowhere_here\nexit\n");

    assert!(
        stderr_of(&out).contains("ls:"),
        "expected an `ls:` error on stderr, got: {}",
        stderr_of(&out)
    );
}

// -------------------------------------------------------------- alias ---

#[test]
fn alias_with_no_args_lists_defined_aliases() {
    let dir = TempDir::new("alias_list");

    let out = run_shell(dir.path(), dir.path(), "alias ll=ls\nalias\nexit\n");

    assert!(
        stdout_of(&out).contains("alias ll='ls'"),
        "expected the alias listing to include ll, got stdout: {}",
        stdout_of(&out)
    );
}

#[test]
fn defining_and_using_an_alias_runs_the_aliased_command() {
    let dir = TempDir::new("alias_use");
    fs::write(dir.path().join("marker.txt"), b"").unwrap();

    let out = run_shell(dir.path(), dir.path(), "alias ll=ls\nll\nexit\n");

    assert!(
        stdout_of(&out).contains("marker.txt"),
        "expected `ll` (aliased to `ls`) to list marker.txt, got stdout: {}",
        stdout_of(&out)
    );
}

// ------------------------------------------------------- chaining -------

#[test]
fn and_or_short_circuit_around_a_failing_cd() {
    let dir = TempDir::new("chain_short_circuit");

    let out = run_shell(
        dir.path(),
        dir.path(),
        "cd does_not_exist && echo should_not_print\n\
         cd does_not_exist || echo should_print\n\
         exit\n",
    );

    let stdout = stdout_of(&out);
    assert!(
        !stdout.contains("should_not_print"),
        "`&&` after a failing cd should not run the next command, got stdout: {stdout}"
    );
    assert!(
        stdout.contains("should_print"),
        "`||` after a failing cd should run the next command, got stdout: {stdout}"
    );
}
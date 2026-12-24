//! `forge check` validates registry/. `forge render` writes the documents made from it.
//! The file format is described in registry/README.md, the reasons in ADR-047.

mod bugs;

use clap::{Parser, Subcommand};
use std::path::{Path, PathBuf};
use std::process::ExitCode;

#[derive(Parser)]
#[command(about, version)]
struct Cli {
    /// Repository root. Default: the nearest parent folder that has registry/.
    #[arg(long, global = true)]
    root: Option<PathBuf>,
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand)]
enum Command {
    /// Validate every record and fail if a generated document is out of date.
    Check,
    /// Write the generated documents.
    Render,
}

fn find_root() -> Option<PathBuf> {
    let cwd = std::env::current_dir().ok()?;
    cwd.ancestors()
        .find(|dir| dir.join("registry").is_dir())
        .map(Path::to_path_buf)
}

fn main() -> ExitCode {
    let cli = Cli::parse();
    let Some(root) = cli.root.or_else(find_root) else {
        eprintln!("forge: no registry/ folder here or in any parent folder");
        return ExitCode::from(2);
    };
    let (count, problems) = run(&root, &cli.command);
    for problem in &problems {
        eprintln!("{problem}");
    }
    if !problems.is_empty() {
        eprintln!("forge: {} problem(s)", problems.len());
        return ExitCode::FAILURE;
    }
    println!("forge: {count} bugs, no problems");
    ExitCode::SUCCESS
}

/// The number of bugs, and everything wrong with them. Anything wrong fails the command.
fn run(root: &Path, command: &Command) -> (usize, Vec<String>) {
    let loaded = bugs::load(root);
    let mut problems = loaded.problems;
    problems.extend(bugs::check(root, &loaded.bugs));

    let page = root.join(bugs::PAGE);
    let current = std::fs::read_to_string(&page).unwrap_or_default();
    problems.extend(bugs::check_none_lost(&current, &loaded.bugs));
    let rendered = bugs::render(&loaded.bugs);
    match command {
        Command::Check => {
            if current != rendered {
                problems.push(format!(
                    "{}: out of date or edited by hand. Edit registry/bugs/ and run `forge render`",
                    bugs::PAGE
                ));
            }
        }
        // Rendering bad records would hide them behind a page that looks fine.
        Command::Render if problems.is_empty() => {
            if let Err(e) = std::fs::write(&page, rendered) {
                problems.push(format!("{}: {e}", bugs::PAGE));
            }
        }
        Command::Render => {}
    }
    (loaded.bugs.len(), problems)
}

#[cfg(test)]
#[path = "main_tests.rs"]
mod tests;

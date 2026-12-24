//! `forge check` validates registry/. `forge render` writes the documents made from it.
//! The file format is described in registry/README.md, the reasons in ADR-047.

mod adr;
mod bugs;
mod claims;
mod records;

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
    let ((bugs, adrs, claims), problems) = run(&root, &cli.command);
    for problem in &problems {
        eprintln!("{problem}");
    }
    if !problems.is_empty() {
        eprintln!("forge: {} problem(s)", problems.len());
        return ExitCode::FAILURE;
    }
    println!("forge: {bugs} bugs, {adrs} decisions and {claims} claims, no problems");
    ExitCode::SUCCESS
}

/// How many bugs, decisions and claims there are, and everything wrong with them. Anything
/// wrong fails the command.
fn run(root: &Path, command: &Command) -> ((usize, usize, usize), Vec<String>) {
    let bugs::Loaded { bugs, mut problems } = bugs::load(root);
    problems.extend(bugs::check(root, &bugs));
    let bugs_page = read(root, bugs::PAGE);
    problems.extend(bugs::check_none_lost(&bugs_page, &bugs));

    let adrs = adr::load(root);
    problems.extend(adrs.problems);
    let adrs = adrs.adrs;
    problems.extend(adr::check(&adrs));
    let adr_page = read(root, adr::PAGE);
    problems.extend(adr::check_none_lost(&adr_page, &adrs));

    let status = claims::load(root);
    problems.extend(status.problems);
    let (claims, next) = (status.claims, status.next.as_ref());
    problems.extend(claims::check(&claims, next, &bugs, records::latest_today()));

    let pages = [
        (bugs::PAGE, bugs::DIR, bugs_page, bugs::render(&bugs)),
        (adr::PAGE, adr::DIR, adr_page, adr::render(&adrs)),
        (
            claims::PAGE,
            "registry",
            read(root, claims::PAGE),
            claims::render(&claims, next, &bugs),
        ),
    ];
    match command {
        Command::Check => {
            for (page, dir, current, rendered) in pages {
                if current != rendered {
                    problems.push(format!(
                        "{page}: out of date or edited by hand. Edit {dir}/ and run `forge render`"
                    ));
                }
            }
        }
        // Rendering bad records would hide them behind a page that looks fine.
        Command::Render if problems.is_empty() => {
            for (page, _, _, rendered) in pages {
                if let Err(e) = std::fs::write(root.join(page), rendered) {
                    problems.push(format!("{page}: {e}"));
                }
            }
        }
        Command::Render => {}
    }
    ((bugs.len(), adrs.len(), claims.len()), problems)
}

fn read(root: &Path, page: &str) -> String {
    std::fs::read_to_string(root.join(page)).unwrap_or_default()
}

#[cfg(test)]
#[path = "main_tests.rs"]
mod tests;

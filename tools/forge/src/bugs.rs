//! Bug records: registry/bugs/PF-NNN.toml, with the long stories in .md files beside them.

use serde::Deserialize;
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::path::Path;
use toml::value::Datetime;

pub const DIR: &str = "registry/bugs";
pub const PAGE: &str = "docs/BUGS.md";
const MAX_TITLE: usize = 200;

/// Never assigned. Any other missing number means a record was deleted.
const UNUSED_IDS: &[u32] = &[88];

/// Closed before the registry asked for a commit or test. Do not add to this list.
const UNRECORDED: &[u32] = &[
    7, 8, 9, 10, 11, 12, 14, 16, 17, 25, 26, 28, 31, 34, 36, 37, 38, 39, 40, 41, 42, 43, 44, 47,
    48, 51, 60, 62, 65, 66, 68, 71, 76, 77, 78, 80, 82,
];

#[derive(Deserialize, Clone, Copy, PartialEq, Eq, Debug)]
#[serde(rename_all = "lowercase")]
pub enum Severity {
    Critical,
    High,
    Medium,
    Low,
    /// Not a fault in the product, such as a research result.
    None,
}

#[derive(Deserialize, Clone, Copy, PartialEq, Eq, Debug)]
#[serde(rename_all = "kebab-case")]
pub enum Status {
    Open,
    InProgress,
    /// Resolved by a code change.
    Fixed,
    /// Resolved by evidence rather than code.
    Closed,
    Wontfix,
}

impl Status {
    fn is_open(self) -> bool {
        matches!(self, Status::Open | Status::InProgress)
    }
}

#[derive(Deserialize, Clone, Copy, PartialEq, Eq, Debug)]
pub enum Lane {
    #[serde(rename = "S1 Backend")]
    Backend,
    #[serde(rename = "S2 Prompting UX")]
    Prompting,
    #[serde(rename = "S3 Plugin UX")]
    Plugin,
    #[serde(rename = "S4 Testing")]
    Testing,
}

#[derive(Deserialize, Debug)]
#[serde(deny_unknown_fields)]
pub struct Bug {
    pub title: String,
    pub severity: Severity,
    pub status: Status,
    pub lane: Lane,
    #[serde(rename = "where")]
    pub location: String,
    pub found: Datetime,
    pub closed: Option<Datetime>,
    #[serde(default)]
    pub closed_by: Vec<String>,
    pub note: Option<String>,
    #[serde(default)]
    pub detail: Vec<String>,
}

#[derive(Default)]
pub struct Loaded {
    pub bugs: BTreeMap<u32, Bug>,
    pub problems: Vec<String>,
}

fn id(n: u32) -> String {
    format!("PF-{n:03}")
}

/// "PF-081" -> 81. Rejects "PF-81" and "PF-0081", which would be a second name for one bug,
/// and a number so large that it can only be a typo.
fn parse_id(name: &str) -> Option<u32> {
    let n = name.strip_prefix("PF-")?.parse().ok()?;
    (id(n) == name && (1..=9999).contains(&n)).then_some(n)
}

pub fn load(root: &Path) -> Loaded {
    let mut out = Loaded::default();
    let entries = match std::fs::read_dir(root.join(DIR)) {
        Ok(entries) => entries,
        Err(e) => {
            out.problems.push(format!("{DIR}: {e}"));
            return out;
        }
    };
    let mut names: Vec<String> = Vec::new();
    for entry in entries {
        match entry.map(|e| e.file_name().into_string()) {
            Ok(Ok(name)) => names.push(name),
            Ok(Err(name)) => out
                .problems
                .push(format!("{DIR}: unreadable name {name:?}")),
            Err(e) => out.problems.push(format!("{DIR}: {e}")),
        }
    }
    names.sort();
    for name in names {
        if name.ends_with(".md") {
            continue;
        }
        let Some(n) = name.strip_suffix(".toml").and_then(parse_id) else {
            out.problems
                .push(format!("{DIR}/{name}: expected PF-NNN.toml or a .md file"));
            continue;
        };
        let text = std::fs::read_to_string(root.join(DIR).join(&name)).map_err(|e| e.to_string());
        match text.and_then(|t| toml::from_str::<Bug>(&t).map_err(|e| e.to_string())) {
            Ok(bug) => {
                out.bugs.insert(n, bug);
            }
            Err(e) => out.problems.push(format!("{DIR}/{name}: {}", e.trim_end())),
        }
    }
    out
}

/// What closed_by may hold, or why it may not.
fn check_evidence(root: &Path, item: &str) -> Result<(), String> {
    if let Some(test) = item.strip_prefix("test:") {
        let (file, name) = test.split_once("::").unwrap_or((test, ""));
        if test.contains(['|', '\n', '\r']) {
            return Err("closed_by can't contain | or a line break".into());
        }
        if !inside(file) || !file.split('/').any(|dir| dir == "tests") {
            return Err(format!(
                "closed_by names a test outside a tests/ folder: {file}"
            ));
        }
        let Ok(text) = std::fs::read_to_string(root.join(file)) else {
            return Err(format!(
                "closed_by names a test file that does not exist: {file}"
            ));
        };
        let name = name.rsplit("::").next().unwrap_or_default();
        return if test.contains("::") && (name.is_empty() || !text.contains(name)) {
            Err(format!("closed_by names a test that {file} does not have"))
        } else {
            Ok(())
        };
    }
    // Also keeps | and line breaks out of the page's table.
    if (7..=40).contains(&item.len())
        && item.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
    {
        return Ok(());
    }
    Err(format!(
        "closed_by must be a commit or test:<path>, not {item:?}"
    ))
}

/// A relative path that stays inside the repository.
fn inside(path: &str) -> bool {
    !path.is_empty()
        && Path::new(path)
            .components()
            .all(|c| matches!(c, std::path::Component::Normal(_)))
}

/// Every PF-NNN written in `text`.
fn mentions(text: &str) -> impl Iterator<Item = u32> + '_ {
    text.split("PF-").skip(1).filter_map(|rest| {
        let digits: String = rest.chars().take_while(char::is_ascii_digit).collect();
        (digits.len() >= 3).then(|| digits.parse().ok())?
    })
}

fn is_date(d: &Datetime) -> bool {
    d.date.is_some() && d.time.is_none() && d.offset.is_none()
}

pub fn check(root: &Path, bugs: &BTreeMap<u32, Bug>) -> Vec<String> {
    let mut problems = Vec::new();
    let mut linked: BTreeSet<&str> = BTreeSet::new();
    for (&n, bug) in bugs {
        let mut say = |what: String| problems.push(format!("{DIR}/{}.toml: {what}", id(n)));
        let title_len = bug.title.chars().count();
        if bug.title.trim().is_empty() || title_len > MAX_TITLE {
            say(format!(
                "title must be 1 to {MAX_TITLE} characters, not {title_len}. Put the rest in a detail file"
            ));
        }
        // These become cells of one table row.
        let note = bug.note.as_deref().unwrap_or_default();
        if bug.location.trim().is_empty() {
            say("where is empty".into());
        }
        if UNUSED_IDS.contains(&n) {
            say("this number was skipped and stays unused".into());
        }
        for (name, text) in [
            ("title", bug.title.as_str()),
            ("where", &bug.location),
            ("note", note),
        ] {
            if text.contains(['|', '\n', '\r']) {
                say(format!("{name} can't contain | or a line break"));
            }
            for other in mentions(text) {
                if !bugs.contains_key(&other) {
                    say(format!(
                        "{name} mentions {}, which does not exist",
                        id(other)
                    ));
                }
            }
        }
        if !is_date(&bug.found) {
            say("found must be a date".into());
        }
        if let Some(closed) = &bug.closed {
            if !is_date(closed) {
                say("closed must be a date".into());
            } else if closed.date < bug.found.date {
                say("closed is earlier than found".into());
            }
        }

        if bug.status.is_open() {
            if bug.closed.is_some() || !bug.closed_by.is_empty() {
                say("has closed or closed_by but is not closed".into());
            }
        } else if bug.closed_by == ["unrecorded"] {
            if !UNRECORDED.contains(&n) {
                say(
                    "\"unrecorded\" is only for old bugs. Name the commit or test that closed it"
                        .into(),
                );
            }
        } else if bug.closed_by.is_empty() {
            if bug.status != Status::Wontfix {
                say("needs closed_by, the commit or test that closed it".into());
            } else if bug.detail.is_empty() {
                say("is wontfix, so it needs a detail file that says why".into());
            }
        } else {
            for item in &bug.closed_by {
                if let Err(why) = check_evidence(root, item) {
                    say(why);
                }
            }
        }

        for file in &bug.detail {
            linked.insert(file);
            let plain = file.ends_with(".md") && inside(file) && !file.contains('/');
            // symlink_metadata doesn't follow a link, so a link is not a file here.
            let found = std::fs::symlink_metadata(root.join(DIR).join(file));
            if !plain || !found.as_ref().is_ok_and(|f| f.is_file()) {
                say(format!("detail file does not exist: {file}"));
            } else if found.is_ok_and(|f| f.len() == 0) {
                say(format!("detail file is empty: {file}"));
            }
        }
    }

    if bugs.is_empty() {
        problems.push(format!("{DIR}: no bug records"));
    }
    let last = bugs.keys().next_back().copied().unwrap_or(0);
    for n in 1..=last {
        if !bugs.contains_key(&n) && !UNUSED_IDS.contains(&n) {
            problems.push(format!(
                "{DIR}/{}.toml: missing. Bug records are never deleted",
                id(n)
            ));
        }
    }
    if let Ok(entries) = std::fs::read_dir(root.join(DIR)) {
        let mut names: Vec<String> = entries
            .flatten()
            .filter_map(|e| e.file_name().into_string().ok())
            .collect();
        names.sort();
        for name in names
            .iter()
            .filter(|n| n.ends_with(".md") && !linked.contains(n.as_str()))
        {
            problems.push(format!("{DIR}/{name}: no bug lists it under detail"));
        }
    }
    problems
}

/// Every bug on the page as it stands must still have a record. This is what notices that the
/// newest one was deleted, which leaves no gap in the numbers.
pub fn check_none_lost(page: &str, bugs: &BTreeMap<u32, Bug>) -> Vec<String> {
    page.lines()
        .filter_map(|line| parse_id(line.strip_prefix("| ")?.split(' ').next()?))
        .filter(|n| !bugs.contains_key(n))
        .map(|n| {
            format!(
                "{DIR}/{}.toml: missing or unreadable, but {PAGE} lists it. Bug records are never deleted",
                id(n)
            )
        })
        .collect()
}

fn closed_cell(bug: &Bug) -> String {
    let named: Vec<String> = bug
        .closed_by
        .iter()
        .filter(|item| *item != "unrecorded")
        .map(|item| format!("`{item}`"))
        .collect();
    let date = bug.closed.as_ref().map(Datetime::to_string);
    let mut cell = match (named.is_empty(), date) {
        (true, None) => String::new(),
        (true, Some(date)) => date,
        (false, None) => named.join(", "),
        (false, Some(date)) => format!("{} ({date})", named.join(", ")),
    };
    if let Some(note) = &bug.note {
        if !cell.is_empty() {
            cell.push_str(" · ");
        }
        cell.push_str(note);
    }
    if cell.is_empty() {
        cell.push('—');
    }
    cell
}

/// The enum's name in the file, so the page and the records always use the same words.
fn severity(s: Severity) -> &'static str {
    match s {
        Severity::Critical => "critical",
        Severity::High => "high",
        Severity::Medium => "medium",
        Severity::Low => "low",
        Severity::None => "none",
    }
}

fn status(s: Status) -> &'static str {
    match s {
        Status::Open => "open",
        Status::InProgress => "in-progress",
        Status::Fixed => "fixed",
        Status::Closed => "closed",
        Status::Wontfix => "wontfix",
    }
}

fn lane(l: Lane) -> &'static str {
    match l {
        Lane::Backend => "S1 Backend",
        Lane::Prompting => "S2 Prompting UX",
        Lane::Plugin => "S3 Plugin UX",
        Lane::Testing => "S4 Testing",
    }
}

pub fn render(bugs: &BTreeMap<u32, Bug>) -> String {
    let mut page = String::from(
        "<!-- Generated by `forge render` from registry/bugs/. Do not edit: change the record instead. -->\n\
         # Bugs\n\n\
         How to add or close one: `registry/README.md`.\n",
    );
    for (heading, open) in [("Open", true), ("Resolved", false)] {
        let rows: Vec<_> = bugs
            .iter()
            .filter(|(_, b)| b.status.is_open() == open)
            .collect();
        let _ = write!(
            page,
            "\n## {heading} ({})\n\n\
             | ID | Title | Severity | Status | Lane | Where | Found | Closed by or note | Detail |\n\
             |---|---|---|---|---|---|---|---|---|\n",
            rows.len()
        );
        for (&n, bug) in rows {
            let detail: Vec<String> = bug
                .detail
                .iter()
                .map(|f| format!("[{f}](../{DIR}/{f})"))
                .collect();
            let _ = writeln!(
                page,
                "| {} | {} | {} | {} | {} | {} | {} | {} | {} |",
                id(n),
                bug.title,
                severity(bug.severity),
                status(bug.status),
                lane(bug.lane),
                bug.location,
                bug.found,
                closed_cell(bug),
                detail.join(", "),
            );
        }
    }
    page
}

#[cfg(test)]
#[path = "bugs_tests.rs"]
mod tests;

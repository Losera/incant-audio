//! Decision records: registry/adr/ADR-NNN.md, TOML between two +++ lines, then the reasoning.

use crate::records::{is_date, mentions, names, parse_id};
use serde::Deserialize;
use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::Path;
use toml::value::Datetime;

pub const DIR: &str = "registry/adr";
pub const PAGE: &str = "docs/decisions.md";
const MAX_TITLE: usize = 200;

/// Never written, or promised to a decision that is still to come. Any other missing number
/// means a record was deleted.
const UNUSED_IDS: &[u32] = &[10, 13, 14, 15, 16, 17, 18, 48];

#[derive(Deserialize, Clone, Copy, PartialEq, Eq, Debug, Default)]
#[serde(rename_all = "lowercase")]
pub enum Status {
    /// Waiting for the owner.
    Proposed,
    #[default]
    Accepted,
    Rejected,
    Superseded,
}

impl Status {
    /// The word in the file, so the page and the records always use the same ones.
    fn word(self) -> &'static str {
        match self {
            Status::Proposed => "proposed",
            Status::Accepted => "accepted",
            Status::Rejected => "rejected",
            Status::Superseded => "superseded",
        }
    }
}

#[derive(Deserialize, Debug)]
#[serde(deny_unknown_fields)]
pub struct Amendment {
    pub date: Datetime,
    pub title: String,
    #[serde(default)]
    pub status: Status,
}

#[derive(Deserialize, Debug)]
#[serde(deny_unknown_fields)]
pub struct Adr {
    pub title: String,
    pub status: Status,
    pub date: Datetime,
    pub decided: Option<Datetime>,
    #[serde(default)]
    pub superseded_by: Vec<String>,
    pub note: Option<String>,
    #[serde(default, rename = "amendment")]
    pub amendments: Vec<Amendment>,
    #[serde(skip)]
    pub body: String,
}

#[derive(Default)]
pub struct Loaded {
    pub adrs: BTreeMap<u32, Adr>,
    pub problems: Vec<String>,
}

fn id(n: u32) -> String {
    format!("ADR-{n:03}")
}

fn parse(text: &str) -> Result<Adr, String> {
    let (facts, body) = text
        .strip_prefix("+++\n")
        .and_then(|rest| rest.split_once("\n+++\n"))
        .ok_or("must start with TOML between two +++ lines")?;
    let mut adr: Adr = toml::from_str(facts).map_err(|e| e.to_string())?;
    adr.body = body.to_string();
    Ok(adr)
}

pub fn load(root: &Path) -> Loaded {
    let (names, problems) = names(root, DIR);
    let mut out = Loaded {
        problems,
        ..Loaded::default()
    };
    for name in names {
        let Some(n) = name
            .strip_suffix(".md")
            .and_then(|stem| parse_id("ADR", stem))
        else {
            out.problems
                .push(format!("{DIR}/{name}: expected ADR-NNN.md"));
            continue;
        };
        let text = std::fs::read_to_string(root.join(DIR).join(&name)).map_err(|e| e.to_string());
        match text.and_then(|t| parse(&t)) {
            Ok(adr) => {
                out.adrs.insert(n, adr);
            }
            Err(e) => out.problems.push(format!("{DIR}/{name}: {}", e.trim_end())),
        }
    }
    out
}

pub fn check(adrs: &BTreeMap<u32, Adr>) -> Vec<String> {
    let mut problems = Vec::new();
    for (&n, adr) in adrs {
        let mut say = |what: String| problems.push(format!("{DIR}/{}.md: {what}", id(n)));
        if UNUSED_IDS.contains(&n) {
            say("this number is on the unused list in tools/forge/src/adr.rs. Take it off when the decision is written".into());
        }
        let note = adr.note.as_deref().unwrap_or_default();
        let titles = std::iter::once(&adr.title).chain(adr.amendments.iter().map(|a| &a.title));
        for title in titles {
            let len = title.chars().count();
            if title.trim().is_empty() || len > MAX_TITLE {
                say(format!(
                    "title must be 1 to {MAX_TITLE} characters, not {len}"
                ));
            }
            if title.contains(['|', '\n', '\r']) {
                say("title can't contain | or a line break".into());
            }
        }
        if note.contains(['|', '\n', '\r']) {
            say("note can't contain | or a line break".into());
        }
        let amended = adr.amendments.iter().map(|a| a.title.as_str());
        let named = [adr.title.as_str(), note].into_iter().chain(amended);
        for other in named.flat_map(|text| mentions("ADR", text)) {
            if !adrs.contains_key(&other) {
                say(format!("mentions {}, which does not exist", id(other)));
            }
        }

        if !is_date(&adr.date) {
            say("date must be a date".into());
        }
        let later = adr
            .decided
            .iter()
            .chain(adr.amendments.iter().map(|a| &a.date));
        for date in later {
            if !is_date(date) {
                say("decided and amendment dates must be dates".into());
            } else if date.date < adr.date.date {
                say(format!("{date} is earlier than the decision itself"));
            }
        }
        if adr.status == Status::Proposed && adr.decided.is_some() {
            say("is proposed, so it can't have a decided date".into());
        }

        if (adr.status == Status::Superseded) == adr.superseded_by.is_empty() {
            say("superseded and superseded_by go together".into());
        }
        for other in &adr.superseded_by {
            match parse_id("ADR", other) {
                // Only a later one, so two can't replace each other.
                Some(o) if o > n && adrs.contains_key(&o) => {}
                _ => say(format!(
                    "superseded_by names {other:?}, which is no later decision"
                )),
            }
        }
        if adr
            .amendments
            .iter()
            .any(|a| a.status == Status::Superseded)
        {
            say("an amendment can't be superseded. Add a new one that says so".into());
        }

        if adr.body.trim().is_empty() {
            say("has no reasoning under the facts".into());
        }
        for a in &adr.amendments {
            if !adr.body.contains(&a.date.to_string()) {
                say(format!(
                    "has an amendment of {} that the text doesn't mention",
                    a.date
                ));
            }
        }
        // A second status in the text would drift from the one above it.
        if adr.body.lines().any(states_a_status) {
            say("states its status again in the text. Keep it in the facts only".into());
        }
    }
    if adrs.is_empty() {
        problems.push(format!("{DIR}: no decision records"));
    }
    let last = adrs.keys().next_back().copied().unwrap_or(0);
    for n in 1..=last {
        if !adrs.contains_key(&n) && !UNUSED_IDS.contains(&n) {
            problems.push(format!(
                "{DIR}/{}.md: missing. Decisions are superseded, never deleted",
                id(n)
            ));
        }
    }
    problems
}

/// Every decision on the page as it stands must still have a record, or deleting the newest
/// would leave no trace.
pub fn check_none_lost(page: &str, adrs: &BTreeMap<u32, Adr>) -> Vec<String> {
    page.lines()
        .filter_map(|line| parse_id("ADR", line.strip_prefix("| [")?.split(']').next()?))
        .filter(|n| !adrs.contains_key(n))
        .map(|n| {
            format!(
                "{DIR}/{}.md: missing or unreadable, but {PAGE} lists it. Decisions are never deleted",
                id(n)
            )
        })
        .collect()
}

/// "Status: x", "**Status:** x", "| **Status** | x |" and the like.
fn states_a_status(line: &str) -> bool {
    let line = line.to_lowercase();
    line.trim_start_matches(|c: char| !c.is_alphanumeric())
        .strip_prefix("status")
        .is_some_and(|rest| {
            rest.trim_start_matches(['*', '_', ' '])
                .starts_with([':', '|'])
        })
}

fn status_cell(adr: &Adr) -> String {
    let mut cell = adr.status.word().to_string();
    if !adr.superseded_by.is_empty() {
        let _ = write!(cell, " by {}", adr.superseded_by.join(", "));
    }
    if let Some(note) = &adr.note {
        let _ = write!(cell, " · {note}");
    }
    cell
}

fn amended_cell(adr: &Adr) -> String {
    let dates: Vec<String> = adr
        .amendments
        .iter()
        .map(|a| match a.status {
            Status::Accepted => a.date.to_string(),
            other => format!("{} ({})", a.date, other.word()),
        })
        .collect();
    if dates.is_empty() {
        "—".into()
    } else {
        dates.join(", ")
    }
}

pub fn render(adrs: &BTreeMap<u32, Adr>) -> String {
    let mut page = String::from(
        "<!-- Generated by `forge render` from registry/adr/. Do not edit: change the record instead. -->\n\
         # Decisions\n\n\
         How to add or change one: `registry/README.md`.\n",
    );
    for (heading, statuses) in [
        ("Waiting for a decision", &[Status::Proposed][..]),
        ("Accepted", &[Status::Accepted]),
        (
            "Rejected or superseded",
            &[Status::Rejected, Status::Superseded],
        ),
    ] {
        let rows: Vec<_> = adrs
            .iter()
            .filter(|(_, a)| statuses.contains(&a.status))
            .collect();
        let _ = write!(
            page,
            "\n## {heading} ({})\n\n| ID | Decision | Date | Amended | Status |\n|---|---|---|---|---|\n",
            rows.len()
        );
        for (&n, adr) in rows {
            let _ = writeln!(
                page,
                "| [{0}](../{DIR}/{0}.md) | {1} | {2} | {3} | {4} |",
                id(n),
                adr.title,
                adr.decided.as_ref().unwrap_or(&adr.date),
                amended_cell(adr),
                status_cell(adr),
            );
        }
    }
    page
}

#[cfg(test)]
#[path = "adr_tests.rs"]
mod tests;

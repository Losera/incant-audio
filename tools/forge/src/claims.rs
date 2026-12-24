//! What works, what is broken and what nobody has checked: registry/claims/NAME.md, plus
//! what comes next in registry/next.toml. STATUS.md is made from both.

use crate::bugs::{self, Bug};
use crate::records::{bad_past_date, facts_and_body, names, parse_id};
use serde::Deserialize;
use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::Path;
use toml::value::{Date, Datetime};

pub const DIR: &str = "registry/claims";
pub const NEXT: &str = "registry/next.toml";
pub const PAGE: &str = "STATUS.md";
const MAX_CLAIM: usize = 200;
/// Longer than this and the reader skips it. The story belongs in a claim or a bug.
const MAX_TEXT: usize = 700;

#[derive(Deserialize, Clone, Copy, PartialEq, Eq, Debug)]
#[serde(rename_all = "lowercase")]
pub enum State {
    Works,
    /// Believed, and never checked.
    Assumed,
    Broken,
}

#[derive(Deserialize, Debug)]
#[serde(deny_unknown_fields)]
pub struct Claim {
    pub claim: String,
    pub state: State,
    #[serde(default)]
    pub bugs: Vec<String>,
    /// 1 is the worst. Only what is broken has one.
    pub rank: Option<u32>,
    /// A command that shows it.
    pub check: Option<String>,
    /// When someone last did.
    pub checked: Option<Datetime>,
    #[serde(skip)]
    pub body: String,
}

#[derive(Deserialize, Debug)]
#[serde(deny_unknown_fields)]
pub struct Item {
    pub title: String,
    pub text: String,
    /// Would move a claim out of `assumed`.
    #[serde(default)]
    pub evidence: bool,
    #[serde(default)]
    pub bugs: Vec<String>,
}

#[derive(Deserialize, Debug)]
#[serde(deny_unknown_fields)]
pub struct Next {
    /// The last day someone read every claim and corrected what was wrong.
    pub reviewed: Datetime,
    #[serde(default)]
    pub next: Vec<Item>,
    #[serde(default)]
    pub later: Vec<Item>,
    #[serde(default)]
    pub waiting: Vec<Item>,
}

#[derive(Default)]
pub struct Loaded {
    pub claims: BTreeMap<String, Claim>,
    pub next: Option<Next>,
    pub problems: Vec<String>,
}

fn is_slug(name: &str) -> bool {
    !name.is_empty()
        && name.split('-').all(|word| {
            !word.is_empty()
                && word
                    .chars()
                    .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit())
        })
}

fn parse(text: &str) -> Result<Claim, String> {
    let (facts, body) = facts_and_body(text)?;
    let mut claim: Claim = toml::from_str(facts).map_err(|e| e.to_string())?;
    claim.body = body.to_string();
    Ok(claim)
}

pub fn load(root: &Path) -> Loaded {
    let (names, problems) = names(root, DIR);
    let mut out = Loaded {
        problems,
        ..Loaded::default()
    };
    for name in names {
        let Some(slug) = name.strip_suffix(".md").filter(|s| is_slug(s)) else {
            out.problems
                .push(format!("{DIR}/{name}: expected lower-case-words.md"));
            continue;
        };
        let text = std::fs::read_to_string(root.join(DIR).join(&name)).map_err(|e| e.to_string());
        match text.and_then(|t| parse(&t)) {
            Ok(claim) => {
                out.claims.insert(slug.to_string(), claim);
            }
            Err(e) => out.problems.push(format!("{DIR}/{name}: {}", e.trim_end())),
        }
    }
    let next = std::fs::read_to_string(root.join(NEXT)).map_err(|e| e.to_string());
    match next.and_then(|t| toml::from_str(&t).map_err(|e| e.to_string())) {
        Ok(next) => out.next = Some(next),
        Err(e) => out.problems.push(format!("{NEXT}: {}", e.trim_end())),
    }
    out
}

/// The named bugs that exist, and a problem for each name that isn't one.
fn known<'a>(
    names: &[String],
    bugs: &'a BTreeMap<u32, Bug>,
    say: &mut impl FnMut(String),
) -> Vec<&'a Bug> {
    let mut found = Vec::new();
    for name in names {
        match parse_id("PF", name).and_then(|n| bugs.get(&n)) {
            Some(bug) => found.push(bug),
            None => say(format!("names {name:?}, which is no bug")),
        }
    }
    found
}

/// One line that keeps its bold and stays countable: the tools find a headline by its stars.
fn check_headline(what: &str, text: &str, say: &mut impl FnMut(String)) {
    let len = text.chars().count();
    if text.trim().is_empty() || len > MAX_CLAIM {
        say(format!(
            "{what} must be 1 to {MAX_CLAIM} characters, not {len}"
        ));
    }
    if text.contains("**") || text.contains(['\n', '\r']) {
        say(format!("{what} can't contain ** or a line break"));
    }
}

pub fn check(
    claims: &BTreeMap<String, Claim>,
    next: Option<&Next>,
    bugs: &BTreeMap<u32, Bug>,
    today: Date,
) -> Vec<String> {
    let mut problems = Vec::new();
    let mut ranks: BTreeMap<u32, &str> = BTreeMap::new();
    for (name, claim) in claims {
        let mut say = |what: String| problems.push(format!("{DIR}/{name}.md: {what}"));
        check_headline("claim", &claim.claim, &mut say);
        if claim.body.trim().is_empty() {
            say("has no text under the facts. Say how you know".into());
        }
        if let Some(wrong) = claim.checked.as_ref().and_then(|d| bad_past_date(d, today)) {
            say(format!("checked {wrong}"));
        }
        // Without this, one changed word takes a claim off the "never checked" list.
        if claim.state == State::Works && claim.check.is_none() && claim.checked.is_none() {
            say("works, says who? Give a check, or the day it was checked".into());
        }
        if claim
            .check
            .as_ref()
            .is_some_and(|c| c.trim().is_empty() || c.contains(['`', '\n', '\r']))
        {
            say("check must be one command, without backticks".into());
        }
        let known = known(&claim.bugs, bugs, &mut say);
        // Otherwise a fixed bug stays on the list of broken things, which happened for 29 days.
        if claim.state != State::Works
            && !known.is_empty()
            && known.iter().all(|b| !b.status.is_open())
        {
            say("every bug it names is resolved. Change its state, or name what is left".into());
        }
        if claim.state == State::Works {
            for name in &claim.bugs {
                if parse_id("PF", name)
                    .and_then(|n| bugs.get(&n))
                    .is_some_and(|b| b.status.is_open())
                {
                    say(format!("can't work while {name} is open"));
                }
            }
        }
        if (claim.state == State::Broken) != claim.rank.is_some() {
            say("a broken claim needs a rank, and no other claim has one".into());
        }
        if let Some(other) = claim.rank.and_then(|r| ranks.insert(r, name)) {
            say(format!("has the same rank as {other}.md"));
        }
    }
    if claims.is_empty() {
        problems.push(format!("{DIR}: no claims"));
    }

    let Some(next) = next else { return problems };
    let mut say = |what: String| problems.push(format!("{NEXT}: {what}"));
    if let Some(wrong) = bad_past_date(&next.reviewed, today) {
        say(format!("reviewed {wrong}"));
    }
    if next.next.len() != 3 {
        say(format!("has {} next items, not three", next.next.len()));
    }
    if !next.next.iter().any(|i| i.evidence) {
        say("one of the three must be `evidence = true`, or the unchecked claims never get a turn (COLLABORATION.md §5)".into());
    }
    for item in next.next.iter().chain(&next.later).chain(&next.waiting) {
        let title = item.title.clone();
        let mut say = |what: String| say(format!("{title:?} {what}"));
        check_headline("title", &item.title, &mut say);
        let len = item.text.chars().count();
        if item.text.trim().is_empty() || len > MAX_TEXT {
            say(format!(
                "needs a text of 1 to {MAX_TEXT} characters, not {len}"
            ));
        }
        if item.text.contains(['\n', '\r']) {
            say("needs a text of one paragraph".into());
        }
        let known = known(&item.bugs, bugs, &mut say);
        if !known.is_empty() && known.iter().all(|b| !b.status.is_open()) {
            say("names only resolved bugs. Take it off the list".into());
        }
    }
    problems
}

/// Ends like a sentence, so the text after it doesn't run on.
fn sentence(text: &str) -> String {
    let text = text.trim();
    if text.ends_with(['.', '!', '?']) {
        text.to_string()
    } else {
        format!("{text}.")
    }
}

/// "PF-079, high, open": from the bug, so the two can't disagree.
fn bug_tags(names: &[String], bugs: &BTreeMap<u32, Bug>) -> String {
    let tags: Vec<String> = names
        .iter()
        .filter_map(|name| {
            let bug = bugs.get(&parse_id("PF", name)?)?;
            Some(format!(
                "{name}, {}, {}",
                bugs::severity(bug.severity),
                bugs::status(bug.status)
            ))
        })
        .collect();
    tags.join("; ")
}

fn line(name: &str, claim: &Claim, bugs: &BTreeMap<u32, Bug>) -> String {
    let mut facts = Vec::new();
    let tags = bug_tags(&claim.bugs, bugs);
    if !tags.is_empty() {
        facts.push(tags);
    }
    match &claim.checked {
        Some(date) => facts.push(format!("checked {date}")),
        // Better said than left for the reader to notice.
        None if claim.state == State::Works => facts.push("no check date".into()),
        None => {}
    }
    let mut line = String::new();
    if !facts.is_empty() {
        let _ = write!(line, " *({})*", facts.join("; "));
    }
    let _ = write!(line, " [Details]({DIR}/{name}.md).");
    if let Some(check) = &claim.check {
        let _ = write!(line, " Check: `{check}`");
    }
    line
}

fn item(item: &Item) -> String {
    let evidence = if item.evidence { "*(evidence)* " } else { "" };
    let mut line = format!("{evidence}**{}**", sentence(&item.title));
    if !item.bugs.is_empty() {
        let _ = write!(line, " *({})*", item.bugs.join(", "));
    }
    let _ = write!(line, " {}", item.text.trim());
    line
}

pub fn render(
    claims: &BTreeMap<String, Claim>,
    next: Option<&Next>,
    bugs: &BTreeMap<u32, Bug>,
) -> String {
    let Some(next) = next else {
        return String::new();
    };
    let of = |state: State| claims.iter().filter(move |(_, c)| c.state == state);
    let mut page = format!(
        "<!-- Generated by `forge render` from registry/. Do not edit: change the record instead. -->\n\
         # PluginForge — Status  ({})\n\n\
         The date is when someone last read every claim and corrected what was wrong.\n\
         How to change anything here: `registry/README.md`.\n\n\
         ## Works — and how we know\n\n",
        next.reviewed
    );
    for (name, claim) in of(State::Works) {
        let _ = writeln!(
            page,
            "- **{}**{}",
            sentence(&claim.claim),
            line(name, claim, bugs)
        );
    }

    page.push_str("\n## Broken — ranked\n\n");
    let mut broken: Vec<_> = of(State::Broken).collect();
    broken.sort_by_key(|(_, c)| c.rank);
    for (i, (name, claim)) in broken.iter().enumerate() {
        let _ = writeln!(
            page,
            "**{}. {}**{}\n",
            i + 1,
            sentence(&claim.claim),
            line(name, claim, bugs)
        );
    }
    page.push_str("### Other open bugs\n\n");
    let shown: Vec<u32> = claims
        .values()
        .filter(|c| c.state != State::Works)
        .flat_map(|c| c.bugs.iter().filter_map(|b| parse_id("PF", b)))
        .collect();
    for (n, bug) in bugs.iter().filter(|(_, b)| b.status.is_open()) {
        if !shown.contains(n) {
            let _ = writeln!(
                page,
                "- PF-{n:03} ({}, {}): {}",
                bugs::severity(bug.severity),
                bugs::status(bug.status),
                sentence(&bug.title)
            );
        }
    }

    page.push_str("\n## Assumed, never checked\n\n");
    for (name, claim) in of(State::Assumed) {
        let _ = writeln!(
            page,
            "- **{}**{}",
            sentence(&claim.claim),
            line(name, claim, bugs)
        );
    }

    page.push_str("\n## Next three things\n\n");
    for (i, it) in next.next.iter().enumerate() {
        let _ = writeln!(page, "{}. {}", i + 1, item(it));
    }
    page.push_str("\n## Later\n\n");
    for it in &next.later {
        let _ = writeln!(page, "- {}", item(it));
    }
    page.push_str("\n## Waiting on you\n\n");
    for (i, it) in next.waiting.iter().enumerate() {
        let _ = writeln!(page, "{}. {}", i + 1, item(it));
    }
    page
}

#[cfg(test)]
#[path = "claims_tests.rs"]
mod tests;

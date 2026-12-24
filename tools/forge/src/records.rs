//! What bugs, decisions and claims have in common.

use std::path::Path;
use toml::value::Datetime;

/// "PF-081" -> 81. Rejects "PF-81" and "PF-0081", which would be a second name for one
/// record, and a number so large that it can only be a typo.
pub fn parse_id(prefix: &str, name: &str) -> Option<u32> {
    let n = name.strip_prefix(prefix)?.strip_prefix('-')?.parse().ok()?;
    (format!("{prefix}-{n:03}") == name && (1..=9999).contains(&n)).then_some(n)
}

/// Every PREFIX-NNN written in `text`.
pub fn mentions<'a>(prefix: &'a str, text: &'a str) -> impl Iterator<Item = u32> + 'a {
    text.split(prefix).skip(1).filter_map(|rest| {
        let digits: String = rest
            .strip_prefix('-')?
            .chars()
            .take_while(char::is_ascii_digit)
            .collect();
        (digits.len() >= 3).then(|| digits.parse().ok())?
    })
}

/// Splits TOML between two +++ lines from the text under it.
pub fn facts_and_body(text: &str) -> Result<(&str, &str), String> {
    text.strip_prefix("+++\n")
        .and_then(|rest| rest.split_once("\n+++\n"))
        .ok_or_else(|| "must start with TOML between two +++ lines".to_string())
}

pub fn is_date(d: &Datetime) -> bool {
    d.date.is_some() && d.time.is_none() && d.offset.is_none()
}

/// The names in a folder, sorted, and a problem for each that can't be read.
pub fn names(root: &Path, dir: &str) -> (Vec<String>, Vec<String>) {
    let (mut names, mut problems) = (Vec::new(), Vec::new());
    match std::fs::read_dir(root.join(dir)) {
        Err(e) => problems.push(format!("{dir}: {e}")),
        Ok(entries) => {
            for entry in entries {
                match entry.map(|e| e.file_name().into_string()) {
                    Ok(Ok(name)) => names.push(name),
                    Ok(Err(name)) => problems.push(format!("{dir}: unreadable name {name:?}")),
                    Err(e) => problems.push(format!("{dir}: {e}")),
                }
            }
        }
    }
    names.sort();
    (names, problems)
}

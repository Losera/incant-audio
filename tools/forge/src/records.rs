//! What bugs, decisions and claims have in common.

use std::path::Path;
use toml::value::{Date, Datetime};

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

/// What is wrong with a day on which something is said to have happened.
pub fn bad_past_date(d: &Datetime, today: Date) -> Option<&'static str> {
    if !is_date(d) {
        Some("must be a date")
    } else if d.date > Some(today) {
        Some("is in the future")
    } else {
        None
    }
}

/// Tomorrow in UTC, because it is already tomorrow somewhere. (Howard Hinnant's
/// `civil_from_days`, for days after 1970.)
pub fn latest_today() -> Date {
    let secs = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_secs());
    date_of(secs / 86_400 + 1)
}

fn date_of(days_since_1970: u64) -> Date {
    let z = days_since_1970 + 719_468;
    let day_of_era = z % 146_097;
    let year_of_era =
        (day_of_era - day_of_era / 1460 + day_of_era / 36_524 - day_of_era / 146_096) / 365;
    let day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    let mp = (5 * day_of_year + 2) / 153;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    Date {
        year: (year_of_era + z / 146_097 * 400 + u64::from(month <= 2)) as u16,
        month: month as u8,
        day: (day_of_year - (153 * mp + 2) / 5 + 1) as u8,
    }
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn days_become_dates() {
        for (days, date) in [
            (0, "1970-01-01"),
            (11_016, "2000-02-29"),
            (20_811, "2026-12-24"),
            (47_540, "2100-02-28"),
            (47_541, "2100-03-01"),
        ] {
            assert_eq!(date_of(days).to_string(), date);
        }
    }
}

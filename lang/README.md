# Languages

`koto.pot` is the template (made by `make pot` from every `tr`/`trc`/`trn` string in `src/`).
To start a language: `cp lang/koto.pot lang/<code>.po`, set `Language`, `X-Language-Name` and
`Plural-Forms` in its header (the code must match the file name), and translate. Lines starting
`TR:` in the template are notes from the code (argument order, width limits).
`python3 tools/lang/check.py` reports what is translated and rejects mismatched `%` conversions.
Choose the language with `ui.lang=<code>` in `/data/koto/settings.ini` (a Settings row comes with the first language;
`pseudo` brackets every string for testing).

A plural form may leave out trailing `%` conversions ("Una pista" for "%d track"); check.py compares conversions of strings xgettext flags c-format; any other translation must not add a printf conversion (many plain strings are used as formats), and a `%` followed by a space and a letter counts as one, so write a percent sign as `%%` (or without the space, as in "100%% de").

# Test-only authored relation

These three documents record one isolated application walkthrough. The title explicitly identifies the relations as fixtures.

- 01-test-overlay-created.json contains the directed link after the first save.
- 02-test-overlay-edited.json contains the same ID after changing its destination to species, its direction to undirected and its text.
- TEST-FIXTURE-manual-links.json is the file after removal and the final reopen. Its links array is empty.

Use --overlay with a copy of the edited JSON to inspect the test relation in a separate session. The application captures came from the test document, independent of the default overlay.

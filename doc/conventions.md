# Code conventions

Conventions this codebase follows beyond ordinary C++ and Qt practice.

## Qt

- **`Q_OBJECT` only on a class that declares signals.** Slots connect through the pointer-to-member `connect`
  overload with no meta-object; every `Q_OBJECT` costs a moc pass and a generated translation unit.
  - Still requires it: `Q_PROPERTY`, `Q_ENUM`, `Q_INVOKABLE`, a slot invoked by name (`SLOT()`, `invokeMethod` with a
    string), `qobject_cast` to the class. Cast to a class without a meta-object with `dynamic_cast`.
  - Without it `tr()` uses the base class's translation context: known and accepted.
- **A UI string that differs per platform comes from qtutils `textForPlatform()`**, not an `#ifdef` per string.
- **A type a signal carries has `operator==`**, and so does the element type of a container it carries, also inside
  `std::optional` or `std::expected`. moc compiles a comparison for every signal argument type; without the operator
  the error is in the generated `moc_*.cpp`, deep in the standard library, and names no line of ours.

## Tests

- **A test name holds no `,`, `[` or `\`.** Catch2 reads them as syntax on its command line, so the name could not
  select its own test; the runner (cpp-template-utils `runCatchSession()`) refuses to run any test while one does.

## Naming

- **Never "chrome" for UI framing**, in code, comments or docs. Name the element: window background, toolbars,
  separators. The word is ambiguous with the browser and with "monochrome".

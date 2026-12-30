// A database connection that compiles each SQL text once and uses the compiled statement again.
//
// Why. node:sqlite frees a statement that is no longer used when the memory is cleaned, inside that
// cleaning, a few microseconds each, and the thread that relays input and the streams without UDP works
// through all of them. A broker that compiled a statement for every use paid most where one request
// compiles many. One list of twelve desktops compiled 101: 20,000 such requests 3 ms apart had 208 holds of
// the thread over 20 ms, 170 of them around a cleaning (up to 92 ms, one every 76 to 115 requests); with
// the statements reused 17, one of them around a cleaning (measured 2026-12-30 on the development PC, which
// holds a waiting thread by itself now and then). One batch of app records compiled 6: there the longest
// cleaning in 100,000 batches was 15 ms, and the longer holds of that path are waits of the thread, which
// reuse does not change.
//
// What a caller sees is what DatabaseSync gave it: `prepare` returns an object of its own for every call,
// with the methods of a StatementSync. Only the compiled statement beneath it is shared, and only where a
// shared one cannot be told from a new one:
// - run, get and all bind every parameter anew, run to the end and leave the statement reset, also when
//   they fail. A statement at rest holds no lock: it stands in the way of no VACUUM, DETACH or close.
// - iterate leaves its statement in the middle of the rows, and a second use of the same statement would
//   end the first ("iterator was invalidated"). So each iteration gets a statement of its own, which is
//   closed when the rows are read to the end or the loop is left.
// - A setting (setReadBigInts and the like) or close changes the statement itself. The object that asks
//   for one moves to a statement of its own first; no other user of the same text sees it.
// - Only statements that read or write rows are kept (SELECT, INSERT, UPDATE, DELETE, REPLACE, WITH).
//   SQLite carries out part of a PRAGMA while it compiles it (foreign_keys, synchronous, busy_timeout: a
//   compiled one that is run again does nothing), so everything else is compiled for each use as before.
// - SQLite compiles a kept statement anew by itself when the schema has changed (ALTER, CREATE, DETACH),
//   so a migration and the records file need nothing here.
// - close, and whatever else ends or replaces the connection, lets go of every kept statement. node:sqlite
//   finalizes them with the connection, so no file stays open because of one.
import { DatabaseSync } from 'node:sqlite';

// How many compiled statements a connection keeps: the least recently used one goes first. The broker has
// about 450 places that name a statement; a text built from parts (a list of `?`, an optional clause) is one
// entry for each form it takes, and cannot grow past this.
export const statementLimit = 512;

const rowStatement = /^\s*(?:SELECT|INSERT|UPDATE|DELETE|REPLACE|WITH)\b/i;
const ended = () => ({ __proto__: null, done: true, value: null });

// The rows of one iteration, read from a statement nobody else has. Closing it at the end keeps it from
// waiting for the memory to be cleaned; an iteration that is dropped half way is freed there, as before.
class Rows extends Iterator {
  #database; #statement; #rows;
  constructor(database, statement, values) {
    super();
    this.#database = database; this.#statement = statement;
    try { this.#rows = statement.iterate(...values); } catch (error) { this.#end(); throw error; }
  }
  #end() {
    const statement = this.#statement;
    if (!statement) return;
    this.#statement = null;
    this.#database.statements.closed++;
    try { statement.close(); } catch { /* finalized with its connection already */ }
  }
  next() {
    if (!this.#statement) return ended();
    let step;
    try { step = this.#rows.next(); } catch (error) { this.#end(); throw error; }
    if (step.done) this.#end();
    return step;
  }
  return() {
    if (!this.#statement) return ended();
    try { return this.#rows.return(); } finally { this.#end(); }
  }
}

// What `prepare` hands out. `#statement` is the shared one until this object needs one of its own.
class Statement {
  #database; #sql; #statement; #own = false;
  constructor(database, sql, statement) { this.#database = database; this.#sql = sql; this.#statement = statement; }
  #mine() {
    if (!this.#own) { this.#statement = this.#database.compile(this.#sql); this.#own = true; }
    return this.#statement;
  }
  run(...values) { return this.#statement.run(...values); }
  get(...values) { return this.#statement.get(...values); }
  all(...values) { return this.#statement.all(...values); }
  columns() { return this.#statement.columns(); }
  get sourceSQL() { return this.#statement.sourceSQL; }
  // Of a shared statement: with the values of whoever ran this text last.
  get expandedSQL() { return this.#statement.expandedSQL; }
  iterate(...values) {
    return this.#own ? this.#statement.iterate(...values) : new Rows(this.#database, this.#database.compile(this.#sql), values);
  }
  setReadBigInts(value) { return this.#mine().setReadBigInts(value); }
  setReturnArrays(value) { return this.#mine().setReturnArrays(value); }
  setAllowBareNamedParameters(value) { return this.#mine().setAllowBareNamedParameters(value); }
  setAllowUnknownNamedParameters(value) { return this.#mine().setAllowUnknownNamedParameters(value); }
  close() { return this.#mine().close(); }
  [Symbol.dispose]() { return this.#mine()[Symbol.dispose](); }
}

export class ReusingDatabase extends DatabaseSync {
  #kept = new Map();
  // For tests and measurements: statements compiled, statements of an iteration closed at its end, and
  // statements kept now. compiled - closed - kept is what was left for the memory cleaning to free.
  statements = { compiled: 0, closed: 0, kept: 0 };
  // A statement of the caller's own, as DatabaseSync.prototype.prepare makes it.
  compile(sql, ...options) { const statement = super.prepare(sql, ...options); this.statements.compiled++; return statement; }
  prepare(sql, ...options) {
    // Options make a statement that differs from the plain one of the same text.
    if (options.length || typeof sql !== 'string') return this.compile(sql, ...options);
    const kept = this.#kept;
    let statement = kept.get(sql);
    if (statement) { kept.delete(sql); kept.set(sql, statement); }
    else {
      if (!rowStatement.test(sql)) return this.compile(sql);
      statement = this.compile(sql);
      kept.set(sql, statement);
      if (kept.size > statementLimit) kept.delete(kept.keys().next().value);
      this.statements.kept = kept.size;
    }
    return new Statement(this, sql, statement);
  }
  #forget() { this.#kept.clear(); this.statements.kept = 0; }
  // The connection ends or becomes another one: node:sqlite finalizes its statements, none is handed out again.
  close() { this.#forget(); return super.close(); }
  open() { this.#forget(); return super.open(); }
  deserialize(...values) { this.#forget(); return super.deserialize(...values); }
  [Symbol.dispose]() { this.#forget(); return super[Symbol.dispose](); }
}

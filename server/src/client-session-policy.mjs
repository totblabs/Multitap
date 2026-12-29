import { HttpError } from './errors.mjs';

export const pcSessionPolicy = 'windows-pc-v1';
export const pcLoginReplaced = 'pc_login_replaced';
export const replacedSessionsPerUser = 32, replacedSessionsTotal = 4096;
// Open sign-ins of one account. Two places are its PC's and its phone's (both-devices-v1), the others its administrator
// pages': an app that signs in ends no page (session-access-store.mjs), so pages must not take up the apps' places.
export const signInsPerAccount = 6, pagesPerAccount = signInsPerAccount - 2;

// both-devices-v1: one PC and one phone of an account can be signed in side by side; two of a kind cannot. A phone is
// the Android app (on a tablet or a television too), a PC is everything else, the browser Console included. The issuer
// stored with a sign-in tells the two apart. A phone's is 'legacy', the name the Android app signed in under before it
// sent the policy headers below; the sign-in history reads it the same way (usage.mjs). It has no name of its own
// because the database knows these four and refuses any other, and because a server that is put back to the version
// before has to read the rows too.
export const phoneIssuer = 'legacy';
export const signInDevice = issuer => issuer === phoneIssuer ? 'phone' : 'pc';
export const signInIssuer = policy => policy.issuer === 'browser-console' ? policy.issuer
  : policy.device === 'phone' ? phoneIssuer : pcSessionPolicy;

// Only the public client-login route calls this parser. Headers are an opt-in
// protocol, not hardware attestation or authority over admin/console issuers.
// The app's own platform for the sign-in history (모니터링) and for the rule
// above: a label, never authority, and only the two app names. A repeated
// header reaches here joined with ", " and is not taken either.
export function clientPlatform(req) {
  const value = req.headers['x-multitap-client-platform'];
  return value === 'android' || value === 'windows' ? value : undefined;
}
// `beside`: this app can sign the account's other device out (POST /auth/logout/others), so it comes in beside it. An
// app that cannot say so takes the place of every sign-in of the account, after its question, as it always did: without
// that button nobody could end the sign-in of a computer left on somewhere from the phone.
export function clientSessionPolicy(req) {
  const policy = req.headers['x-multitap-session-policy'];
  const intent = req.headers['x-multitap-login-intent'];
  const platform = clientPlatform(req);
  if (policy === undefined && intent === undefined) return { issuer: 'legacy', device: platform === 'windows' ? 'pc' : 'phone', beside: false };
  const count = name => (req.rawHeaders ?? []).filter((value, index) => index % 2 === 0 && value.toLowerCase() === name).length;
  if (count('x-multitap-session-policy') > 1 || count('x-multitap-login-intent') > 1 ||
      policy !== pcSessionPolicy || !['interactive-v1', 'recovery-v1', 'confirmable-v1'].includes(intent)) throw new HttpError(400, 'invalid_session_policy');
  return { issuer: pcSessionPolicy, loginIntent: intent, device: platform === 'android' ? 'phone' : 'pc', beside: req.headers['x-multitap-both-devices'] === 'v1' };
}

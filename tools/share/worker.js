// The drop-off for "Share my scans" (Retro Tracks, RetroShelf): takes parcels from the apps and keeps them until they are
// fetched. Runs as a free Cloudflare Worker with a D1 database.
//
//   POST /share            a parcel: gzip, 400 KB at most. Answers 204.
//   GET  /parcels?after=0  the next parcel after that number, as it came; its number in the header "x-parcel" (204: none left)
//   DELETE /parcels?upto=9 forgets the parcels up to that number, once they were fetched
// The last two only with the key (the secret READ_KEY).
//
// It never looks into a parcel, never runs or shows anything of one, and keeps no address of who sent it.

const MOST = 400_000;            // bytes of one parcel
const ROOM = 350_000_000;        // bytes kept at most (a free database holds 500 MB)
const none = (status) => new Response(null, { status });

export default {
  async fetch(request, env) {
    const { pathname, searchParams } = new URL(request.url);
    try {
      if (pathname === "/share") return request.method === "POST" ? await take(request, env) : none(405);
      if (pathname === "/parcels") {
        if (!(await allowed(request, env))) return none(404);
        if (request.method === "GET") return await give(searchParams, env);
        if (request.method === "DELETE") return await forget(searchParams, env);
        return none(405);
      }
      return none(404);
    } catch (e) {
      console.log("failed: " + (e && e.message));
      return none(503);
    }
  },
};

async function take(request, env) {
  // Twenty parcels a minute from one place at most, where a rate limit is bound as SLOW (it needn't be). The address is only
  // counted by, not written down.
  if (env.SLOW) {
    const { success } = await env.SLOW.limit({ key: request.headers.get("cf-connecting-ip") || "" });
    if (!success) return none(429);
  }
  const said = Number(request.headers.get("content-length"));
  if (!(said >= 20 && said <= MOST)) return none(413);
  const body = new Uint8Array(await request.arrayBuffer());
  if (body.length !== said || body[0] !== 0x1f || body[1] !== 0x8b || body[2] !== 8) return none(400);
  const kept = await env.DB.prepare("SELECT bytes FROM total WHERE id = 1").first();
  if (kept && kept.bytes + body.length > ROOM) return none(507);
  await env.DB.batch([
    env.DB.prepare("INSERT INTO parcels (at, size, body) VALUES (?1, ?2, ?3)").bind(Date.now(), body.length, body),
    env.DB.prepare("INSERT INTO total (id, bytes) VALUES (1, ?1) ON CONFLICT (id) DO UPDATE SET bytes = bytes + ?1").bind(body.length),
  ]);
  return none(204);
}

async function allowed(request, env) {
  const given = (request.headers.get("authorization") || "").replace(/^Bearer /, "");
  if (!env.READ_KEY || env.READ_KEY.length < 20 || !given) return false;
  // (Compared by their sums, which takes the same time whatever is wrong.)
  const sum = async (t) => new Uint8Array(await crypto.subtle.digest("SHA-256", new TextEncoder().encode(t)));
  const [a, b] = await Promise.all([sum(given), sum(env.READ_KEY)]);
  let off = 0;
  for (let i = 0; i < a.length; i++) off |= a[i] ^ b[i];
  return off === 0;
}

const whole = (v) => (/^\d{1,15}$/.test(v || "") ? Number(v) : 0);

async function give(params, env) {
  const row = await env.DB.prepare("SELECT id, at, body FROM parcels WHERE id > ?1 ORDER BY id LIMIT 1").bind(whole(params.get("after"))).first();
  if (!row) return none(204);
  return new Response(new Uint8Array(row.body), { headers: { "content-type": "application/octet-stream", "x-parcel": String(row.id), "x-at": String(row.at) } });
}

async function forget(params, env) {
  const upto = whole(params.get("upto"));
  await env.DB.batch([
    env.DB.prepare("DELETE FROM parcels WHERE id <= ?1").bind(upto),
    env.DB.prepare("INSERT INTO total (id, bytes) VALUES (1, 0) ON CONFLICT (id) DO UPDATE SET bytes = (SELECT COALESCE(SUM(size), 0) FROM parcels)"),
  ]);
  return none(204);
}

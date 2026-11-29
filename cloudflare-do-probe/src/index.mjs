import { DurableObject } from 'cloudflare:workers';

export class StorageProbe extends DurableObject {
  async ping() {
    const saved = await this.ctx.storage.get('initialized');
    if (saved === undefined) await this.ctx.storage.put('initialized', true);
    return saved === undefined || saved === true;
  }
}

export default {
  async fetch(request, env) {
    if (new URL(request.url).pathname !== '/health') return new Response(null, { status: 404 });
    const probe = env.PROBE.get(env.PROBE.idFromName('health'));
    const storageReady = await probe.ping();
    return Response.json({ ok: storageReady, storage: 'durable-object' });
  },
};

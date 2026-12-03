// Safe first deployment. This Worker has no checkout or calculation endpoint.
export default {
  async fetch(request) {
    const pathname = new URL(request.url).pathname;
    if (request.method === 'GET' && pathname === '/api/health') {
      return Response.json({ ok: false, bootstrap: true, checkoutReady: false,
        calculationReady: false }, { headers: { 'cache-control': 'no-store' } });
    }
    return Response.json({ error: 'Calculator is not configured' }, {
      status: 503, headers: { 'cache-control': 'no-store' }
    });
  }
};

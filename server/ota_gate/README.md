# Update gate

Hands out each update image once per address, so a board that downloads an update and can never install it (system
1.2.1 to 1.2.202 with an exFAT card) stops restarting. What it answers and why: `nv_ota_gate.py`; the whole reasoning
and the alternatives: `docs/OTA.md`, "Boards that cannot install". Tests: `tests/tools/test_ota_gate.py`.

**Not installed yet.** It sees the address of every board that updates (in RAM only, hashed, never logged), so before
turning it on add this to the public notice (`server/appstore/privacy.html`):

> Quando il dispositivo scarica un aggiornamento, il nostro server usa l'indirizzo IP per non inviarlo due volte di
> seguito. L'indirizzo resta solo in memoria, in forma cifrata a senso unico, per 60 giorni al massimo, e non viene
> scritto in nessun registro.
>
> When the device downloads an update, our server uses its IP address to avoid sending it twice in a row. The address is
> kept only in memory, as a one-way hash, for at most 60 days, and is never written to any log.

Install (load rules of the server: one small Python process, 64 MB at most):

    scp nv_ota_gate.py nv-ota-gate.service <user>@nucleoos.indexhub.it:/tmp/
    sudo install -m 644 /tmp/nv_ota_gate.py /usr/local/lib/
    sudo install -m 644 /tmp/nv-ota-gate.service /etc/systemd/system/
    sudo systemctl daemon-reload && sudo systemctl enable --now nv-ota-gate
    # nginx: the two locations of ota_gate.nginx.conf in the site's HTTPS server block, then
    sudo nginx -t && sudo systemctl reload nginx
    # SELinux enforcing: let nginx reach a local port (once)
    sudo setsebool -P httpd_can_network_connect 1

Check: `curl https://nucleoos.indexhub.it/ota/gate` says `nv-ota-gate 1`; the same image asked twice with `curl -i`
gives 302, then 410.

Turn it on and off for what a channel serves now (the image and its signature do not change):

    python tools/dist.py gate on  [--channel beta] [--rev3]
    python tools/dist.py gate off [--channel beta] [--rev3]

A restart of the service forgets everyone: a board that cannot install restarts once more, no worse.

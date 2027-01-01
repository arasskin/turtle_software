# DrawDo app links

Link the CMake target `drawdo_links` and include `drawdo_app_links.h`.
The application supplies URL prefixes, numeric route kinds and optional
validators. Register schemes and associated domains in the host app.

```c
enum { DOCUMENT = 1 };
static const DrawdoAppLinksRule routes[] = {
    {"https://example.org/doc/", DOCUMENT, valid_document_id},
    {"notes://doc/", DOCUMENT, valid_document_id},
};

bool open_url(const char *url) {
  return drawdo_app_links_receive(url, routes, sizeof(routes) / sizeof(*routes));
}
```

Matching is literal and case sensitive. The first matching prefix owns
the entire suffix, even if its validator rejects it. Validate before
calling `drawdo_app_links_post(kind, key, event_id)` for a non-URL event.

Use `drawdo_app_links_wake` to attach a thread-safe wake function. The owner loop
takes one copied event with `drawdo_app_links_take`. A newer accepted event replaces
a pending one. Early arrivals survive until the loop attaches. Pass NULL
to detach the wake function. The mailbox is process-wide.

Keys can occupy up to 1023 bytes. The last 16 nonempty event IDs, each
up to 255 bytes, suppress repeated deliveries for the process lifetime.
Oversized values are rejected. Use a unique ID across all route kinds.

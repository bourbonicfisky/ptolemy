// Single-use Snow Leopard CFNetwork smoke test, no system proxy changes.
#include <CoreFoundation/CoreFoundation.h>
#include <CFNetwork/CFNetwork.h>
#include <CommonCrypto/CommonDigest.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <netdb.h>
#include <sys/socket.h>

int main(void) {
    alarm(35);
    int port = PT_PROXY_PORT;
    if (!port) {
        struct addrinfo hints = {0}, *addresses = NULL;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        int result = getaddrinfo("chatgpt.com", "443", &hints, &addresses);
        if (result || !addresses) {
            printf("FAIL: guest IPv4 DNS (%d), HTTPS untested\n", result);
            return 1;
        }
        freeaddrinfo(addresses);
        puts("PASS: guest IPv4 DNS");
        fflush(stdout);
    }
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &port);
    const void *keys[] = {kCFNetworkProxiesHTTPEnable, kCFNetworkProxiesHTTPProxy,
                          kCFNetworkProxiesHTTPPort};
    const void *values[] = {kCFBooleanTrue, CFSTR("10.0.2.2"), number};
    CFDictionaryRef proxy = CFDictionaryCreate(NULL, keys, values, 3,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFURLRef url = CFURLCreateWithString(NULL, port ? CFSTR("http://chatgpt.com/robots.txt")
                                                     : CFSTR("https://chatgpt.com/robots.txt"), NULL);
    CFHTTPMessageRef request = CFHTTPMessageCreateRequest(NULL, CFSTR("GET"), url, kCFHTTPVersion1_1);
    CFReadStreamRef stream = CFReadStreamCreateForHTTPRequest(NULL, request);
    if (!stream || (port && !CFReadStreamSetProperty(stream, kCFStreamPropertyHTTPProxy, proxy)) ||
        !CFReadStreamOpen(stream)) {
        puts("FAIL: CFNetwork setup");
        return 1;
    }
    CC_SHA256_CTX hash;
    CC_SHA256_Init(&hash);
    UInt8 buffer[8192], digest[CC_SHA256_DIGEST_LENGTH];
    long total = 0, n;
    while ((n = CFReadStreamRead(stream, buffer, sizeof(buffer))) > 0) {
        total += n;
        if (total > 4194304) return 1;
        CC_SHA256_Update(&hash, buffer, (CC_LONG)n);
    }
    if (n < 0) {
        CFStreamError e = CFReadStreamGetError(stream);
        printf("FAIL: CFNetwork domain %ld error %d\n", (long)e.domain, e.error);
        return 1;
    }
    CFHTTPMessageRef reply = (CFHTTPMessageRef)CFReadStreamCopyProperty(stream,
        kCFStreamPropertyHTTPResponseHeader);
    long status = reply ? CFHTTPMessageGetResponseStatusCode(reply) : 0;
    printf("CFNetwork HTTP %ld, %ld bytes\n", status, total);
    if (status != 200 || total == 0) return 1;
    CC_SHA256_Final(digest, &hash);
    char actual[65], expected[65];
    for (int i = 0; i < sizeof(digest); ++i)
        snprintf(actual + 2*i, 3, "%02x", digest[i]);
    puts(actual);
    int matches = 1;
    if (!port) {
        puts("PASS: guest CFNetwork HTTPS using system trust");
    } else {
        CFStringRef header = CFHTTPMessageCopyHeaderFieldValue(reply, CFSTR("X-Ptolemy-SHA256"));
        matches = header && CFStringGetLength(header) == 64 &&
            CFStringGetCString(header, expected, sizeof(expected), kCFStringEncodingASCII) &&
            !strcmp(expected, actual);
        if (header) CFRelease(header);
        puts(matches ? "PASS: host and guest SHA-256 match" : "FAIL: missing or incorrect digest");
    }
    CFReadStreamClose(stream);
    CFRelease(reply);
    CFRelease(stream);
    CFRelease(request);
    CFRelease(url);
    CFRelease(proxy);
    CFRelease(number);
    return matches ? 0 : 1;
}

// Copyright 2025 Robert Bosch GmbH
//
// SPDX-License-Identifier: Apache-2.0

#include <stdbool.h>
#include <stdio.h>
#include <dse/clib/collections/vector.h>
#include <dse/ncodec/codec.h>
#include <dse/ncodec/interface/frame.h>
#include <dse/ncodec/stream/stream.h>
#include <dse/logger.h>

#define UNUSED(x) ((void)x)


char* network_mime_type_value(const char* mime_type, const char* key)
{
    NCODEC* nc = ncodec_create(mime_type);
    char*   value = NULL;

    for (int i = 0; i >= 0; i++) {
        NCodecConfigItem nci = ncodec_stat(nc, &i);
        if (nci.name && strcmp(nci.name, key) == 0) {
            value = strdup(nci.value);
            break;
        }
    }

    ncodec_close(nc);
    return value;
}


/* Push a NCodec Frame to an FMU binary variable, containing msg, and encode if
 * requested.*/
void network_push(const char* mime_type, uint8_t** buffer, size_t* len,
    int32_t id, const char* msg, bool ascii85)
{
    if (buffer == NULL || len == 0) return;

    /* Free and reset the variable buffer/len. */
    if (*buffer != NULL) free(*buffer);
    *buffer = NULL;
    *len = 0;

    /* Storage for the Frame. */
    NCodecInstance* nc = ncodec_create(mime_type);
    if (nc == NULL) return;
    nc->stream = ncodec_buffer_stream_create(1024);

    /* Create the Frame. */
    char* type = network_mime_type_value((char*)mime_type, "type");
    if (strcmp(type, "frame") == 0) {
        ncodec_write(nc, &(struct NCodecCanMessage){
                             .frame_id = id,
                             .frame_type = CAN_FD_BASE_FRAME,
                             .buffer = (uint8_t*)msg,
                             .len = strlen(msg) + 1,
                         });
        ncodec_flush(nc);
    }

    /* Get access to the stream data (containing the frame). */
    size_t   stream_len = 0;
    uint8_t* stream_data = NULL;
    nc->stream->seek(nc, 0, NCODEC_SEEK_SET);
    nc->stream->read(nc, &stream_data, &stream_len, NCODEC_POS_NC);

    /* Copy the stream to the buffer (i.e. FMU variable)*/
    if (ascii85) {
        *buffer = (uint8_t*)ncodec_ascii85_encode(
            (const char*)stream_data, stream_len);
        *len = strlen((const char*)*buffer) + 1;
    } else {
        *buffer = malloc(stream_len);
        memcpy(*buffer, stream_data, stream_len);
        *len = stream_len;
    }

    /* Release the local resources. */
    ncodec_close(nc);
    free(type);
}


void network_pull(const char* mime_type, const uint8_t* buffer, size_t len,
    char* msg, size_t msg_len, bool ascii85)
{
    if (msg == NULL || msg_len == 0) return;
    memset(msg, 0, msg_len);  // will be filled with strings, null separator.

    if (buffer == NULL || len == 0) return;
    char* msg_pos = msg;

    /* Setup a NCodec. */
    NCodecInstance* nc = ncodec_create(mime_type);
    if (nc == NULL) return;
    nc->stream = ncodec_buffer_stream_create(1024);
    char* type = network_mime_type_value((char*)mime_type, "type");

    /* Copy buffer into the NCodec stream. */
    if (ascii85) {
        size_t _l = 0;
        char*  _b = ncodec_ascii85_decode((const char*)buffer, &_l);
        if (_l) {
            nc->stream->write(nc, (uint8_t*)_b, _l);
            free(_b);
        }
    } else {
        nc->stream->write(nc, (uint8_t*)buffer, len);
    }

    /* Read the contained messages, extracting to msg. */
    ncodec_seek(nc, 0, NCODEC_SEEK_SET);
    if (strcmp(type, "frame") == 0) {
        NCodecCanMessage nc_msg = {};
        while (ncodec_read(nc, &nc_msg) >= 0) {
            size_t remaining = msg_len - (size_t)(msg_pos - msg);
            if (remaining < 2) break;
            if (nc_msg.buffer == NULL || nc_msg.len == 0) continue;
            const char* payload = (const char*)nc_msg.buffer;
            const char* end = memchr(payload, '\0', nc_msg.len);
            size_t payload_len =
                end ? (size_t)(end - payload) : nc_msg.len;
            if (payload_len == 0) continue;
            size_t copy_len = payload_len;
            if (copy_len > remaining - 2) copy_len = remaining - 2;
            memcpy(msg_pos, payload, copy_len);
            msg_pos[copy_len] = '\0';
            msg_pos += copy_len + 1;
            *msg_pos = '\0';
            if (copy_len < payload_len) break;
        }
    }
    ncodec_close(nc);
    free(type);
}

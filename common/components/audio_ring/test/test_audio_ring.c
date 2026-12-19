/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_ring.h"
#include "unity.h"

#include <pthread.h>
#include <stdint.h>
#include <string.h>

static uint8_t storage[64];
static audio_ring_t ring;

static void fill_seq(uint8_t *p, size_t n, uint8_t start)
{
    for (size_t i = 0; i < n; i++) {
        p[i] = (uint8_t)(start + i);
    }
}

static void test_init_rejects_bad_capacity(void)
{
    audio_ring_t r;
    TEST_ASSERT_FALSE(audio_ring_init(&r, storage, 0));
    TEST_ASSERT_FALSE(audio_ring_init(&r, storage, 48));
    TEST_ASSERT_FALSE(audio_ring_init(&r, NULL, 64));
    TEST_ASSERT_TRUE(audio_ring_init(&r, storage, 64));
    TEST_ASSERT_EQUAL_size_t(64, audio_ring_capacity(&r));
    TEST_ASSERT_EQUAL_size_t(0, audio_ring_level(&r));
    TEST_ASSERT_EQUAL_size_t(64, audio_ring_space(&r));
}

static void test_write_read_roundtrip(void)
{
    uint8_t in[40], out[40];
    fill_seq(in, sizeof in, 1);
    TEST_ASSERT_TRUE(audio_ring_init(&ring, storage, sizeof storage));
    TEST_ASSERT_EQUAL_size_t(40, audio_ring_write(&ring, in, 40));
    TEST_ASSERT_EQUAL_size_t(40, audio_ring_level(&ring));
    TEST_ASSERT_EQUAL_size_t(40, audio_ring_read(&ring, out, 40));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(in, out, 40);
    TEST_ASSERT_EQUAL_size_t(0, audio_ring_level(&ring));
}

static void test_wraparound_preserves_order(void)
{
    uint8_t in[48], out[48];
    TEST_ASSERT_TRUE(audio_ring_init(&ring, storage, sizeof storage));
    /* Move the indices close to the end of the storage. */
    fill_seq(in, 48, 0);
    TEST_ASSERT_TRUE(audio_ring_write_all(&ring, in, 48));
    TEST_ASSERT_TRUE(audio_ring_read_all(&ring, out, 48));
    /* This write crosses the physical end of the buffer. */
    fill_seq(in, 48, 100);
    TEST_ASSERT_TRUE(audio_ring_write_all(&ring, in, 48));
    memset(out, 0, sizeof out);
    TEST_ASSERT_TRUE(audio_ring_read_all(&ring, out, 48));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(in, out, 48);
}

static void test_full_ring_drops_new_data_and_counts(void)
{
    uint8_t in[64], extra[8] = {0};
    fill_seq(in, 64, 0);
    TEST_ASSERT_TRUE(audio_ring_init(&ring, storage, sizeof storage));
    TEST_ASSERT_TRUE(audio_ring_write_all(&ring, in, 60));
    TEST_ASSERT_FALSE(audio_ring_write_all(&ring, extra, 8));
    TEST_ASSERT_EQUAL_UINT32(1, audio_ring_overruns(&ring));
    TEST_ASSERT_EQUAL_UINT32(8, audio_ring_dropped_bytes(&ring));
    /* Partial write fills the remaining 4 bytes and counts the other 4 as dropped. */
    TEST_ASSERT_EQUAL_size_t(4, audio_ring_write(&ring, extra, 8));
    TEST_ASSERT_EQUAL_UINT32(2, audio_ring_overruns(&ring));
    TEST_ASSERT_EQUAL_UINT32(12, audio_ring_dropped_bytes(&ring));
    TEST_ASSERT_EQUAL_size_t(0, audio_ring_space(&ring));
}

static void test_peek_does_not_consume(void)
{
    uint8_t in[10], out[10];
    fill_seq(in, 10, 7);
    TEST_ASSERT_TRUE(audio_ring_init(&ring, storage, sizeof storage));
    audio_ring_write_all(&ring, in, 10);
    TEST_ASSERT_EQUAL_size_t(10, audio_ring_peek(&ring, out, 10));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(in, out, 10);
    TEST_ASSERT_EQUAL_size_t(10, audio_ring_level(&ring));
}

static void test_skip_discards_oldest(void)
{
    uint8_t in[20], out[5];
    fill_seq(in, 20, 0);
    TEST_ASSERT_TRUE(audio_ring_init(&ring, storage, sizeof storage));
    audio_ring_write_all(&ring, in, 20);
    TEST_ASSERT_EQUAL_size_t(15, audio_ring_skip(&ring, 15));
    TEST_ASSERT_TRUE(audio_ring_read_all(&ring, out, 5));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(in + 15, out, 5);
    TEST_ASSERT_EQUAL_size_t(0, audio_ring_skip(&ring, 4));
}

static void test_read_all_refuses_short_data(void)
{
    uint8_t in[4] = {1, 2, 3, 4}, out[8];
    TEST_ASSERT_TRUE(audio_ring_init(&ring, storage, sizeof storage));
    audio_ring_write_all(&ring, in, 4);
    TEST_ASSERT_FALSE(audio_ring_read_all(&ring, out, 8));
    TEST_ASSERT_EQUAL_size_t(4, audio_ring_level(&ring));
}

static void test_flush(void)
{
    uint8_t in[30] = {0};
    TEST_ASSERT_TRUE(audio_ring_init(&ring, storage, sizeof storage));
    audio_ring_write_all(&ring, in, 30);
    audio_ring_flush(&ring);
    TEST_ASSERT_EQUAL_size_t(0, audio_ring_level(&ring));
    TEST_ASSERT_EQUAL_size_t(64, audio_ring_space(&ring));
}

/* ---- Two-thread stress: the consumer must see an unbroken sequence of 32-bit counters. ---- */

#define STRESS_WORDS (2u * 1000u * 1000u)
static uint8_t stress_storage[4096];
static audio_ring_t stress_ring;
static volatile int stress_error;

static void *producer(void *arg)
{
    uint32_t next = 0, chunk[37];
    unsigned lcg = 12345;
    while (next < STRESS_WORDS) {
        lcg = lcg * 1103515245u + 12345u;
        size_t n = 1 + (lcg >> 16) % 37;
        if (n > STRESS_WORDS - next) {
            n = STRESS_WORDS - next;
        }
        for (size_t i = 0; i < n; i++) {
            chunk[i] = next + (uint32_t)i;
        }
        if (audio_ring_write_all(&stress_ring, chunk, n * sizeof(uint32_t))) {
            next += (uint32_t)n;
        }
    }
    return arg;
}

static void *consumer(void *arg)
{
    uint32_t expect = 0, chunk[29];
    unsigned lcg = 999;
    while (expect < STRESS_WORDS && !stress_error) {
        lcg = lcg * 1103515245u + 12345u;
        size_t want = (1 + (lcg >> 16) % 29) * sizeof(uint32_t);
        size_t level = audio_ring_level(&stress_ring) & ~(sizeof(uint32_t) - 1);
        size_t n = audio_ring_read(&stress_ring, chunk, want < level ? want : level);
        for (size_t i = 0; i < n / sizeof(uint32_t); i++) {
            if (chunk[i] != expect++) {
                stress_error = 1;
                break;
            }
        }
    }
    return arg;
}

static void test_two_thread_stress(void)
{
    pthread_t p, c;
    stress_error = 0;
    TEST_ASSERT_TRUE(audio_ring_init(&stress_ring, stress_storage, sizeof stress_storage));
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&c, NULL, consumer, NULL));
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&p, NULL, producer, NULL));
    pthread_join(p, NULL);
    pthread_join(c, NULL);
    TEST_ASSERT_EQUAL_INT(0, stress_error);
    TEST_ASSERT_EQUAL_size_t(0, audio_ring_level(&stress_ring));
}

void run_audio_ring_tests(void)
{
    RUN_TEST(test_init_rejects_bad_capacity);
    RUN_TEST(test_write_read_roundtrip);
    RUN_TEST(test_wraparound_preserves_order);
    RUN_TEST(test_full_ring_drops_new_data_and_counts);
    RUN_TEST(test_peek_does_not_consume);
    RUN_TEST(test_skip_discards_oldest);
    RUN_TEST(test_read_all_refuses_short_data);
    RUN_TEST(test_flush);
    RUN_TEST(test_two_thread_stress);
}

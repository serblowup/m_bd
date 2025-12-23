#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <ctype.h>

#define SALT_SIZE 16
#define HASH_SIZE 32
#define ITERATIONS 10000

// Функция для вычисления SHA-256
char* compute_sha256(const char *input) {
    unsigned char hash[SHA256_DIGEST_LENGTH];
    char *result = malloc((SHA256_DIGEST_LENGTH * 2 + 1) * sizeof(char));
    
    if (!result) return NULL;
    
    EVP_MD_CTX *mdctx = EVP_MD_CTX_new();
    if (!mdctx) {
        free(result);
        return NULL;
    }
    
    // Используем SHA-256 (не SHA3-256!)
    if (EVP_DigestInit_ex(mdctx, EVP_sha256(), NULL) != 1 ||
        EVP_DigestUpdate(mdctx, input, strlen(input)) != 1 ||
        EVP_DigestFinal_ex(mdctx, hash, NULL) != 1) {
        EVP_MD_CTX_free(mdctx);
        free(result);
        return NULL;
    }
    
    EVP_MD_CTX_free(mdctx);
    
    for (int i = 0; i < SHA256_DIGEST_LENGTH; i++) {
        sprintf(result + (i * 2), "%02x", hash[i]);
    }
    result[SHA256_DIGEST_LENGTH * 2] = '\0';
    
    return result;
}

// Создание хеша пароля с солью (PBKDF2)
char* create_password_hash(const char *password) {
    unsigned char salt[SALT_SIZE];
    unsigned char hash[HASH_SIZE];
    char *result = malloc((SALT_SIZE * 2 + HASH_SIZE * 2 + 2) * sizeof(char));
    
    if (!result) return NULL;
    
    // Генерируем случайную соль
    if (RAND_bytes(salt, SALT_SIZE) != 1) {
        free(result);
        return NULL;
    }
    
    // Создаем хеш с использованием PBKDF2
    if (PKCS5_PBKDF2_HMAC(password, strlen(password),
                          salt, SALT_SIZE,
                          ITERATIONS,
                          EVP_sha256(),
                          HASH_SIZE, hash) != 1) {
        free(result);
        return NULL;
    }
    
    // Формат: соль(hex):хеш(hex)
    char *ptr = result;
    for (int i = 0; i < SALT_SIZE; i++) {
        sprintf(ptr, "%02x", salt[i]);
        ptr += 2;
    }
    *ptr++ = ':';
    for (int i = 0; i < HASH_SIZE; i++) {
        sprintf(ptr, "%02x", hash[i]);
        ptr += 2;
    }
    *ptr = '\0';
    
    return result;
}

// Проверка пароля (поддержка SHA-256 и PBKDF2)
int verify_password(const char *password, const char *stored_hash) {
    if (!stored_hash || !password) {
        return 0;
    }
    
    // Проверяем формат: если начинается с "sha256:", то используем SHA-256
    if (strncmp(stored_hash, "sha256:", 7) == 0) {
        // SHA-256 хеш (для sec, admin, oper)
        const char *expected_hash = stored_hash + 7; // Пропускаем "sha256:"
        char *computed_hash = compute_sha256(password);
        
        if (!computed_hash) {
            return 0;
        }
        
        int result = (strcmp(computed_hash, expected_hash) == 0);
        free(computed_hash);
        return result;
    }
    
    // Проверяем, что это стандартный формат PBKDF2
    // Формат должен быть: соль(32 hex символа):хеш(64 hex символа)
    if (strlen(stored_hash) != (SALT_SIZE * 2 + 1 + HASH_SIZE * 2)) {
        return 0;
    }
    
    // Проверяем, что есть разделитель ':'
    char *colon = strchr(stored_hash, ':');
    if (!colon || colon != stored_hash + SALT_SIZE * 2) {
        return 0;
    }
    
    char salt_hex[SALT_SIZE * 2 + 1];
    char expected_hash_hex[HASH_SIZE * 2 + 1];
    
    // Извлекаем соль и хеш
    strncpy(salt_hex, stored_hash, SALT_SIZE * 2);
    salt_hex[SALT_SIZE * 2] = '\0';
    strcpy(expected_hash_hex, stored_hash + SALT_SIZE * 2 + 1);
    
    // Конвертируем соль из hex
    unsigned char salt[SALT_SIZE];
    for (int i = 0; i < SALT_SIZE; i++) {
        sscanf(salt_hex + i * 2, "%02hhx", &salt[i]);
    }
    
    // Хешируем введенный пароль с использованием PBKDF2
    unsigned char computed_hash[HASH_SIZE];
    if (PKCS5_PBKDF2_HMAC(password, strlen(password),
                          salt, SALT_SIZE,
                          ITERATIONS,
                          EVP_sha256(),
                          HASH_SIZE, computed_hash) != 1) {
        return 0;
    }
    
    // Сравниваем хеши
    char computed_hash_hex[HASH_SIZE * 2 + 1];
    for (int i = 0; i < HASH_SIZE; i++) {
        sprintf(computed_hash_hex + i * 2, "%02x", computed_hash[i]);
    }
    computed_hash_hex[HASH_SIZE * 2] = '\0';
    
    return strcmp(computed_hash_hex, expected_hash_hex) == 0;
}

// Регистрация пользователя (теперь используем login вместо username)
char* register_user(sqlite3 *db, const char *login, const char *password) {
    sqlite3_stmt *stmt;
    char *error_msg = NULL;
    
    // Проверка существования пользователя
    const char *check_sql = "SELECT id FROM users WHERE login = ?";
    if (sqlite3_prepare_v2(db, check_sql, -1, &stmt, NULL) != SQLITE_OK) {
        error_msg = malloc(256);
        if (error_msg) {
            snprintf(error_msg, 256, "Database error: %s", sqlite3_errmsg(db));
        }
        return error_msg;
    }
    
    sqlite3_bind_text(stmt, 1, login, -1, SQLITE_STATIC);
    
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        sqlite3_finalize(stmt);
        error_msg = strdup("Login already exists");
        return error_msg;
    }
    sqlite3_finalize(stmt);
    
    // Создаем хеш пароля (для обычных пользователей - PBKDF2)
    char *password_hash = create_password_hash(password);
    if (!password_hash) {
        error_msg = strdup("Failed to hash password");
        return error_msg;
    }
    
    // Вставляем пользователя с ролью 'u' (обычный пользователь)
    const char *insert_sql = "INSERT INTO users (login, password_hash, role) VALUES (?, ?, 'u')";
    if (sqlite3_prepare_v2(db, insert_sql, -1, &stmt, NULL) != SQLITE_OK) {
        free(password_hash);
        error_msg = malloc(256);
        if (error_msg) {
            snprintf(error_msg, 256, "Database error: %s", sqlite3_errmsg(db));
        }
        return error_msg;
    }
    
    sqlite3_bind_text(stmt, 1, login, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, password_hash, -1, SQLITE_STATIC);
    
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        error_msg = malloc(256);
        if (error_msg) {
            snprintf(error_msg, 256, "Failed to register user: %s", sqlite3_errmsg(db));
        }
    } else {
        error_msg = strdup("success");
    }
    
    free(password_hash);
    sqlite3_finalize(stmt);
    return error_msg;
}

// Аутентификация пользователя (теперь используем login вместо username)
char* authenticate_user(sqlite3 *db, const char *login, const char *password,
                       int *user_id, char **role) {
    sqlite3_stmt *stmt;
    char *error_msg = NULL;
    
    const char *sql = "SELECT id, password_hash, role FROM users WHERE login = ?";
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        error_msg = malloc(256);
        if (error_msg) {
            snprintf(error_msg, 256, "Database error: %s", sqlite3_errmsg(db));
        }
        return error_msg;
    }
    
    sqlite3_bind_text(stmt, 1, login, -1, SQLITE_STATIC);
    
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        error_msg = strdup("User not found");
        return error_msg;
    }
    
    *user_id = sqlite3_column_int(stmt, 0);
    const char *stored_hash = (const char*)sqlite3_column_text(stmt, 1);
    *role = strdup((const char*)sqlite3_column_text(stmt, 2));
    
    // Проверяем пароль
    if (!verify_password(password, stored_hash)) {
        sqlite3_finalize(stmt);
        free(*role);
        error_msg = strdup("Invalid password");
        return error_msg;
    }
    
    sqlite3_finalize(stmt);
    error_msg = strdup("success");
    return error_msg;
}

// Функция для создания пользователя с определенной ролью
char* create_user_with_role(sqlite3 *db, const char *login, const char *password, const char *role) {
    sqlite3_stmt *stmt;
    char *error_msg = NULL;
    
    // Проверка существования пользователя
    const char *check_sql = "SELECT id FROM users WHERE login = ?";
    if (sqlite3_prepare_v2(db, check_sql, -1, &stmt, NULL) != SQLITE_OK) {
        error_msg = malloc(256);
        if (error_msg) {
            snprintf(error_msg, 256, "Database error: %s", sqlite3_errmsg(db));
        }
        return error_msg;
    }
    
    sqlite3_bind_text(stmt, 1, login, -1, SQLITE_STATIC);
    
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        sqlite3_finalize(stmt);
        error_msg = strdup("Login already exists");
        return error_msg;
    }
    sqlite3_finalize(stmt);
    
    // Создаем хеш пароля
    char *password_hash = NULL;
    
    // Для спец. пользователей (sec, admin, oper) используем SHA-256
    // Для остальных - PBKDF2
    if (role[0] == 's' || role[0] == 'a' || role[0] == 'o') {
        char *hash = compute_sha256(password);
        if (!hash) {
            error_msg = strdup("Failed to hash password");
            return error_msg;
        }
        
        password_hash = malloc(7 + strlen(hash) + 1); // "sha256:" + hash + '\0'
        if (!password_hash) {
            free(hash);
            error_msg = strdup("Memory allocation error");
            return error_msg;
        }
        
        sprintf(password_hash, "sha256:%s", hash);
        free(hash);
    } else {
        password_hash = create_password_hash(password);
    }
    
    if (!password_hash) {
        error_msg = strdup("Failed to hash password");
        return error_msg;
    }
    
    // Вставляем пользователя
    const char *insert_sql = "INSERT INTO users (login, password_hash, role) VALUES (?, ?, ?)";
    if (sqlite3_prepare_v2(db, insert_sql, -1, &stmt, NULL) != SQLITE_OK) {
        free(password_hash);
        error_msg = malloc(256);
        if (error_msg) {
            snprintf(error_msg, 256, "Database error: %s", sqlite3_errmsg(db));
        }
        return error_msg;
    }
    
    sqlite3_bind_text(stmt, 1, login, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, password_hash, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, role, -1, SQLITE_STATIC);
    
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        error_msg = malloc(256);
        if (error_msg) {
            snprintf(error_msg, 256, "Failed to create user: %s", sqlite3_errmsg(db));
        }
    } else {
        error_msg = strdup("success");
    }
    
    free(password_hash);
    sqlite3_finalize(stmt);
    return error_msg;
}
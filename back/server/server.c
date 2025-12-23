#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <errno.h>
#include <ctype.h>
#include <stdarg.h>
#include <time.h>

#define PORT 8080
#define BUFFER_SIZE 4096
#define MAX_PATH_LENGTH 256

typedef struct {
    char method[16];
    char path[MAX_PATH_LENGTH];
    char *body;
    size_t body_length;
    char content_type[128];
} HttpRequest;

typedef struct {
    int status_code;
    char *content;
    size_t content_length;
    char content_type[128];
} HttpResponse;

// Прототипы функций из auth.c
char* create_password_hash(const char *password);
int verify_password(const char *password, const char *stored_hash);
char* register_user(sqlite3 *db, const char *login, const char *password);
char* authenticate_user(sqlite3 *db, const char *login, const char *password,
                       int *user_id, char **role);
char* create_user_with_role(sqlite3 *db, const char *login, const char *password, const char *role);
char* compute_sha256(const char *input);

// Функция для декодирования URL-кодированных символов
char* url_decode(const char* src) {
    size_t src_len = strlen(src);
    char* decoded = malloc(src_len + 1);
    if (!decoded) return NULL;
    
    char* dest = decoded;
    
    while (*src) {
        if (*src == '%' && src[1] && src[2] && isxdigit(src[1]) && isxdigit(src[2])) {
            // Декодируем hex-значение
            int hex_val;
            sscanf(src + 1, "%2x", &hex_val);
            *dest++ = hex_val;
            src += 3;
        } else if (*src == '+') {
            *dest++ = ' ';
            src++;
        } else {
            *dest++ = *src++;
        }
    }
    
    *dest = '\0';
    return decoded;
}

HttpRequest parse_request(const char *buffer) {
    HttpRequest req = {0};
    const char *line_end;
    const char *line_start = buffer;
    
    line_end = strstr(line_start, "\r\n");
    if (line_end) {
        sscanf(line_start, "%15s %255s", req.method, req.path);
        line_start = line_end + 2;
    }
    
    while ((line_end = strstr(line_start, "\r\n")) && line_end != line_start) {
        char header[256];
        strncpy(header, line_start, line_end - line_start);
        header[line_end - line_start] = '\0';
        
        if (strstr(header, "Content-Type:")) {
            sscanf(header, "Content-Type: %127s", req.content_type);
        }
        
        line_start = line_end + 2;
    }
    
    if (strstr(line_start, "\r\n")) {
        req.body = strdup(line_start + 2);
        if (req.body) {
            req.body_length = strlen(req.body);
        }
    }
    
    return req;
}

int send_file(int client_socket, const char *filepath, const char *content_type) {
    FILE *file = fopen(filepath, "rb");
    if (!file) {
        return 0;
    }
    
    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);
    
    if (file_size <= 0) {
        fclose(file);
        return 0;
    }
    
    char *content = malloc(file_size);
    if (!content) {
        fclose(file);
        return 0;
    }
    
    size_t read_size = fread(content, 1, file_size, file);
    fclose(file);
    
    if (read_size != (size_t)file_size) {
        free(content);
        return 0;
    }
    
    // Создаем полный HTTP-ответ
    const char *status_text = "OK";
    size_t header_len = snprintf(NULL, 0, 
        "HTTP/1.1 200 %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n"
        "\r\n",
        status_text, content_type, read_size);
    
    char *response = malloc(header_len + read_size);
    if (!response) {
        free(content);
        return 0;
    }
    
    // Записываем заголовки
    sprintf(response,
        "HTTP/1.1 200 %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n"
        "\r\n",
        status_text, content_type, read_size);
    
    // Копируем содержимое файла
    memcpy(response + header_len, content, read_size);
    
    // Отправляем весь ответ сразу
    ssize_t sent = send(client_socket, response, header_len + read_size, 0);
    
    free(response);
    free(content);
    return sent > 0;
}

char* create_http_response(HttpResponse res) {
    char *response;
    const char *status_text;
    
    switch(res.status_code) {
        case 200: status_text = "OK"; break;
        case 201: status_text = "Created"; break;
        case 400: status_text = "Bad Request"; break;
        case 401: status_text = "Unauthorized"; break;
        case 404: status_text = "Not Found"; break;
        case 500: status_text = "Internal Server Error"; break;
        default: status_text = "OK";
    }
    
    size_t header_len = snprintf(NULL, 0, 
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Connection: close\r\n"
        "\r\n",
        res.status_code, status_text, res.content_type, res.content_length);
    
    response = malloc(header_len + res.content_length + 1);
    if (!response) {
        return NULL;
    }
    
    sprintf(response,
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Connection: close\r\n"
        "\r\n",
        res.status_code, status_text, res.content_type, res.content_length);
    
    if (res.content && res.content_length > 0) {
        memcpy(response + header_len, res.content, res.content_length);
    }
    response[header_len + res.content_length] = '\0';
    
    return response;
}

char* get_products_json(sqlite3 *db) {
    sqlite3_stmt *stmt;
    const char *sql = "SELECT p.id, p.article, p.name, p.brand, p.price, p.total_quantity, p.image_url, c.name as category_name "
                     "FROM products p "
                     "LEFT JOIN categories c ON p.category_id = c.id "
                     "ORDER BY p.name";
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Database error\"}");
    }
    
    char *json = malloc(16384);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"products\":[");
    
    int first = 1;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) {
            strcat(json, ",");
        }
        first = 0;
        
        int id = sqlite3_column_int(stmt, 0);
        const char *article = (const char*)sqlite3_column_text(stmt, 1);
        const char *name = (const char*)sqlite3_column_text(stmt, 2);
        const char *brand = (const char*)sqlite3_column_text(stmt, 3);
        double price = sqlite3_column_double(stmt, 4);
        int total_quantity = sqlite3_column_int(stmt, 5);
        const char *image_url = (const char*)sqlite3_column_text(stmt, 6);
        const char *category = (const char*)sqlite3_column_text(stmt, 7);
        
        char item[512];
        snprintf(item, sizeof(item), 
                "{\"id\":%d,\"article\":\"%s\",\"name\":\"%s\",\"brand\":\"%s\",\"price\":%.2f,\"total_quantity\":%d,\"image_url\":\"%s\",\"category\":\"%s\"}",
                id, article, name, brand ? brand : "", price, total_quantity, 
                image_url ? image_url : "default.jpg",
                category ? category : "");
        
        if (strlen(json) + strlen(item) < 16384) {
            strcat(json, item);
        }
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

char* context_search_json(sqlite3 *db, const char *article) {
    sqlite3_stmt *stmt;
    const char *sql = "SELECT p.id, p.article, p.name, p.brand, p.price, p.total_quantity, p.image_url, c.name as category_name "
                     "FROM products p "
                     "LEFT JOIN categories c ON p.category_id = c.id "
                     "WHERE p.article = ? "
                     "LIMIT 1";
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Database error\"}");
    }
    
    sqlite3_bind_text(stmt, 1, article, -1, SQLITE_STATIC);
    
    char *json = malloc(2048);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"products\":[");
    
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        int id = sqlite3_column_int(stmt, 0);
        const char *article = (const char*)sqlite3_column_text(stmt, 1);
        const char *name = (const char*)sqlite3_column_text(stmt, 2);
        const char *brand = (const char*)sqlite3_column_text(stmt, 3);
        double price = sqlite3_column_double(stmt, 4);
        int total_quantity = sqlite3_column_int(stmt, 5);
        const char *image_url = (const char*)sqlite3_column_text(stmt, 6);
        const char *category = (const char*)sqlite3_column_text(stmt, 7);
        
        char item[1024];
        snprintf(item, sizeof(item), 
                "{\"id\":%d,\"article\":\"%s\",\"name\":\"%s\",\"brand\":\"%s\",\"price\":%.2f,\"total_quantity\":%d,\"image_url\":\"%s\",\"category\":\"%s\"}",
                id, article, name, brand ? brand : "", price, total_quantity, 
                image_url ? image_url : "default.jpg",
                category ? category : "");
        
        if (strlen(json) + strlen(item) < 2048) {
            strcat(json, item);
        }
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

char* attribute_search_json(sqlite3 *db, const char *query) {
    sqlite3_stmt *stmt;
    char sql[1024];
    
    if (!query || strlen(query) == 0) {
        return strdup("{\"error\":\"Пустой запрос для атрибутивного поиска\"}");
    }
    
    snprintf(sql, sizeof(sql), 
            "SELECT p.id, p.article, p.name, p.brand, p.price, p.total_quantity, p.image_url, c.name as category_name "
            "FROM products p "
            "LEFT JOIN categories c ON p.category_id = c.id "
            "WHERE p.name LIKE ? OR p.brand LIKE ? OR c.name LIKE ? "
            "ORDER BY p.name "
            "LIMIT 50");
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Database error\"}");
    }
    
    char like_query[256];
    snprintf(like_query, sizeof(like_query), "%%%s%%", query);
    
    sqlite3_bind_text(stmt, 1, like_query, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, like_query, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, like_query, -1, SQLITE_STATIC);
    
    char *json = malloc(16384);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"products\":[");
    
    int first = 1;
    int count = 0;
    
    while (sqlite3_step(stmt) == SQLITE_ROW && count < 50) {
        if (!first) {
            strcat(json, ",");
        }
        first = 0;
        count++;
        
        int id = sqlite3_column_int(stmt, 0);
        const char *article = (const char*)sqlite3_column_text(stmt, 1);
        const char *name = (const char*)sqlite3_column_text(stmt, 2);
        const char *brand_name = (const char*)sqlite3_column_text(stmt, 3);
        double price = sqlite3_column_double(stmt, 4);
        int total_quantity = sqlite3_column_int(stmt, 5);
        const char *image_url = (const char*)sqlite3_column_text(stmt, 6);
        const char *category_name = (const char*)sqlite3_column_text(stmt, 7);
        
        char item[1024];
        snprintf(item, sizeof(item), 
                "{\"id\":%d,\"article\":\"%s\",\"name\":\"%s\",\"brand\":\"%s\",\"price\":%.2f,\"total_quantity\":%d,\"image_url\":\"%s\",\"category\":\"%s\"}",
                id, article, name, brand_name ? brand_name : "", price, total_quantity,
                image_url ? image_url : "default.jpg",
                category_name ? category_name : "");
        
        if (strlen(json) + strlen(item) < 16384) {
            strcat(json, item);
        }
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

char* universal_search_json(sqlite3 *db, const char *query) {
    if (!query || strlen(query) == 0) {
        return strdup("{\"error\":\"Укажите поисковый запрос\"}");
    }
    
    char *context_result = context_search_json(db, query);
    
    if (context_result && strstr(context_result, "\"products\":[{") != NULL) {
        return context_result;
    }
    
    free(context_result);
    
    return attribute_search_json(db, query);
}

char* get_categories_json(sqlite3 *db) {
    sqlite3_stmt *stmt;
    const char *sql = "SELECT id, name FROM categories ORDER BY name";
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Database error\"}");
    }
    
    char *json = malloc(4096);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"categories\":[");
    
    int first = 1;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) {
            strcat(json, ",");
        }
        first = 0;
        
        int id = sqlite3_column_int(stmt, 0);
        const char *name = (const char*)sqlite3_column_text(stmt, 1);
        
        char item[256];
        snprintf(item, sizeof(item), "{\"id\":%d,\"name\":\"%s\"}", id, name);
        
        if (strlen(json) + strlen(item) < 4096) {
            strcat(json, item);
        }
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

char* get_brands_json(sqlite3 *db) {
    sqlite3_stmt *stmt;
    const char *sql = "SELECT DISTINCT brand FROM products WHERE brand IS NOT NULL AND brand != '' ORDER BY brand";
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Database error\"}");
    }
    
    char *json = malloc(4096);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"brands\":[");
    
    int first = 1;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) {
            strcat(json, ",");
        }
        first = 0;
        
        const char *brand = (const char*)sqlite3_column_text(stmt, 0);
        
        char item[256];
        snprintf(item, sizeof(item), "\"%s\"", brand);
        
        if (strlen(json) + strlen(item) < 4096) {
            strcat(json, item);
        }
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

char* get_users_json(sqlite3 *db) {
    sqlite3_stmt *stmt;
    const char *sql = "SELECT id, login, role, created_at FROM users ORDER BY login";
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Database error\"}");
    }
    
    char *json = malloc(8192);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"users\":[");
    
    int first = 1;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) {
            strcat(json, ",");
        }
        first = 0;
        
        int id = sqlite3_column_int(stmt, 0);
        const char *login = (const char*)sqlite3_column_text(stmt, 1);
        const char *role = (const char*)sqlite3_column_text(stmt, 2);
        const char *created_at = (const char*)sqlite3_column_text(stmt, 3);
        
        char item[512];
        snprintf(item, sizeof(item), 
                "{\"id\":%d,\"login\":\"%s\",\"role\":\"%s\",\"created_at\":\"%s\"}",
                id, 
                login ? login : "",
                role ? role : "u", 
                created_at ? created_at : "");
        
        if (strlen(json) + strlen(item) < 8192) {
            strcat(json, item);
        }
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

char* get_user_cart_json(sqlite3 *db, int user_id) {
    sqlite3_stmt *stmt;
    const char *sql = "SELECT c.id, c.product_id, p.name, p.brand, p.price, p.image_url, c.quantity, p.total_quantity "
                     "FROM cards c "
                     "JOIN products p ON c.product_id = p.id "
                     "WHERE c.user_id = ? "
                     "ORDER BY c.added_at DESC";
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Database error\"}");
    }
    
    sqlite3_bind_int(stmt, 1, user_id);
    
    char *json = malloc(8192);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"cart_items\":[");
    
    int first = 1;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) {
            strcat(json, ",");
        }
        first = 0;
        
        int cart_id = sqlite3_column_int(stmt, 0);
        int product_id = sqlite3_column_int(stmt, 1);
        const char *name = (const char*)sqlite3_column_text(stmt, 2);
        const char *brand = (const char*)sqlite3_column_text(stmt, 3);
        double price = sqlite3_column_double(stmt, 4);
        const char *image_url = (const char*)sqlite3_column_text(stmt, 5);
        int quantity = sqlite3_column_int(stmt, 6);
        int total_quantity = sqlite3_column_int(stmt, 7);
        
        double total_price = price * quantity;
        
        char item[512];
        snprintf(item, sizeof(item), 
                "{\"cart_id\":%d,\"product_id\":%d,\"name\":\"%s\",\"brand\":\"%s\",\"price\":%.2f,\"quantity\":%d,\"total_price\":%.2f,\"image_url\":\"%s\",\"available_quantity\":%d}",
                cart_id, product_id, name, brand ? brand : "", price, quantity, total_price,
                image_url ? image_url : "default.jpg", total_quantity);
        
        if (strlen(json) + strlen(item) < 8192) {
            strcat(json, item);
        }
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

char* get_user_orders_json(sqlite3 *db, int user_id) {
    sqlite3_stmt *stmt;
    const char *sql = "SELECT o.id, o.product_name, o.quantity, o.total_price, o.status, o.created_at, p.image_url "
                     "FROM orders o "
                     "LEFT JOIN products p ON o.product_id = p.id "
                     "WHERE o.user_id = ? "
                     "ORDER BY o.created_at DESC";
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Database error\"}");
    }
    
    sqlite3_bind_int(stmt, 1, user_id);
    
    char *json = malloc(8192);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"orders\":[");
    
    int first = 1;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) {
            strcat(json, ",");
        }
        first = 0;
        
        int order_id = sqlite3_column_int(stmt, 0);
        const char *product_name = (const char*)sqlite3_column_text(stmt, 1);
        int quantity = sqlite3_column_int(stmt, 2);
        double total_price = sqlite3_column_double(stmt, 3);
        const char *status = (const char*)sqlite3_column_text(stmt, 4);
        const char *created_at = (const char*)sqlite3_column_text(stmt, 5);
        const char *image_url = (const char*)sqlite3_column_text(stmt, 6);
        
        const char *status_text = "";
        if (status) {
            if (strcmp(status, "pending") == 0) status_text = "Ожидает";
            else if (strcmp(status, "processing") == 0) status_text = "В обработке";
            else if (strcmp(status, "shipped") == 0) status_text = "Отправлен";
            else if (strcmp(status, "delivered") == 0) status_text = "Доставлен";
            else if (strcmp(status, "cancelled") == 0) status_text = "Отменен";
        }
        
        char item[512];
        snprintf(item, sizeof(item), 
                "{\"id\":%d,\"product_name\":\"%s\",\"quantity\":%d,\"total_price\":%.2f,\"status\":\"%s\",\"status_text\":\"%s\",\"created_at\":\"%s\",\"image_url\":\"%s\"}",
                order_id, product_name, quantity, total_price, status, status_text, 
                created_at ? created_at : "",
                image_url ? image_url : "default.jpg");
        
        if (strlen(json) + strlen(item) < 8192) {
            strcat(json, item);
        }
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

char* get_db_stats_json(sqlite3 *db) {
    char *json = malloc(2048);
    if (!json) {
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    sqlite3_stmt *stmt;
    int users_count = 0, products_count = 0, categories_count = 0, orders_count = 0, cards_count = 0;
    
    const char *count_sql = "SELECT 'users', COUNT(*) FROM users UNION "
                           "SELECT 'products', COUNT(*) FROM products UNION "
                           "SELECT 'categories', COUNT(*) FROM categories UNION "
                           "SELECT 'orders', COUNT(*) FROM orders UNION "
                           "SELECT 'cards', COUNT(*) FROM cards";
    
    if (sqlite3_prepare_v2(db, count_sql, -1, &stmt, NULL) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *table = (const char*)sqlite3_column_text(stmt, 0);
            int count = sqlite3_column_int(stmt, 1);
            
            if (strcmp(table, "users") == 0) users_count = count;
            else if (strcmp(table, "products") == 0) products_count = count;
            else if (strcmp(table, "categories") == 0) categories_count = count;
            else if (strcmp(table, "orders") == 0) orders_count = count;
            else if (strcmp(table, "cards") == 0) cards_count = count;
        }
        sqlite3_finalize(stmt);
    }
    
    int page_size = 0, page_count = 0;
    
    if (sqlite3_prepare_v2(db, "PRAGMA page_size;", -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            page_size = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }
    
    if (sqlite3_prepare_v2(db, "PRAGMA page_count;", -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            page_count = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }
    
    long db_size = (long)page_size * page_count;
    
    snprintf(json, 2048, 
            "{\"stats\":{"
            "\"users\":%d,"
            "\"products\":%d,"
            "\"categories\":%d,"
            "\"orders\":%d,"
            "\"cards\":%d,"
            "\"db_size\":%ld,"
            "\"db_size_mb\":%.2f"
            "}}",
            users_count, products_count, categories_count, orders_count, cards_count,
            db_size, db_size / (1024.0 * 1024.0));
    
    return json;
}

char* get_orders_json(sqlite3 *db) {
    sqlite3_stmt *stmt;
    const char *sql = "SELECT o.id, u.login as username, o.product_name, o.quantity, o.total_price, o.status, o.created_at "
                     "FROM orders o "
                     "JOIN users u ON o.user_id = u.id "
                     "ORDER BY o.created_at DESC";
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Database error\"}");
    }
    
    char *json = malloc(8192);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"orders\":[");
    
    int first = 1;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) {
            strcat(json, ",");
        }
        first = 0;
        
        int id = sqlite3_column_int(stmt, 0);
        const char *username = (const char*)sqlite3_column_text(stmt, 1);
        const char *product_name = (const char*)sqlite3_column_text(stmt, 2);
        int quantity = sqlite3_column_int(stmt, 3);
        double total_price = sqlite3_column_double(stmt, 4);
        const char *status = (const char*)sqlite3_column_text(stmt, 5);
        const char *created_at = (const char*)sqlite3_column_text(stmt, 6);
        
        char item[512];
        snprintf(item, sizeof(item), 
                "{\"id\":%d,\"username\":\"%s\",\"product_name\":\"%s\",\"quantity\":%d,\"total_price\":%.2f,\"status\":\"%s\",\"created_at\":\"%s\"}",
                id, username, product_name, quantity, total_price, status, created_at);
        
        if (strlen(json) + strlen(item) < 8192) {
            strcat(json, item);
        }
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

void parse_search_params(const char *path, char **query) {
    *query = NULL;
    
    const char *query_start = strchr(path, '?');
    if (!query_start) return;
    
    query_start++;
    
    const char *q_param = strstr(query_start, "q=");
    if (!q_param) return;
    
    q_param += 2;
    
    const char *param_end = q_param;
    while (*param_end && *param_end != '&' && *param_end != ' ') {
        param_end++;
    }
    
    size_t len = param_end - q_param;
    if (len > 0) {
        *query = malloc(len + 1);
        if (*query) {
            strncpy(*query, q_param, len);
            (*query)[len] = '\0';
            
            char *decoded = url_decode(*query);
            if (decoded) {
                free(*query);
                *query = decoded;
            }
        }
    }
}

void parse_form_data(const char *body, char *login, char *password, int is_login) {
    char *body_copy = strdup(body);
    char *token;
    
    token = strtok(body_copy, "&");
    while (token != NULL) {
        char *key = token;
        char *value = strchr(token, '=');
        if (value) {
            *value = '\0';
            value++;
            
            char *p = value;
            while (*p) {
                if (*p == '+') *p = ' ';
                p++;
            }
            
            if (strcmp(key, "login") == 0) {
                strncpy(login, value, 99);
                login[99] = '\0';
            } else if (strcmp(key, "password") == 0) {
                strncpy(password, value, 99);
                password[99] = '\0';
            }
        }
        token = strtok(NULL, "&");
    }
    
    free(body_copy);
}

// Новые функции для работы со структурой БД
char* get_tables_json(sqlite3 *db) {
    sqlite3_stmt *stmt;
    const char *sql = "SELECT name, sql FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name";
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Database error\"}");
    }
    
    char *json = malloc(16384);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"tables\":[");
    
    int first = 1;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) {
            strcat(json, ",");
        }
        first = 0;
        
        const char *name = (const char*)sqlite3_column_text(stmt, 0);
        const char *sql_text = (const char*)sqlite3_column_text(stmt, 1);
        
        // Экранируем кавычки в SQL
        char *escaped_sql = malloc((strlen(sql_text) * 2) + 1);
        if (escaped_sql) {
            char *dest = escaped_sql;
            const char *src = sql_text;
            while (*src) {
                if (*src == '"' || *src == '\\') {
                    *dest++ = '\\';
                }
                *dest++ = *src++;
            }
            *dest = '\0';
        } else {
            escaped_sql = strdup(sql_text ? sql_text : "");
        }
        
        char item[2048];
        snprintf(item, sizeof(item), 
                "{\"name\":\"%s\",\"sql\":\"%s\"}", 
                name ? name : "", 
                escaped_sql ? escaped_sql : "");
        
        if (strlen(json) + strlen(item) < 16384) {
            strcat(json, item);
        }
        
        if (escaped_sql) free(escaped_sql);
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

char* get_table_info_json(sqlite3 *db, const char *table_name) {
    char sql[512];
    snprintf(sql, sizeof(sql), "PRAGMA table_info(%s);", table_name);
    
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return strdup("{\"error\":\"Таблица не найдена\"}");
    }
    
    char *json = malloc(8192);
    if (!json) {
        sqlite3_finalize(stmt);
        return strdup("{\"error\":\"Memory allocation error\"}");
    }
    
    strcpy(json, "{\"table\":\"");
    strcat(json, table_name);
    strcat(json, "\",\"columns\":[");
    
    int first = 1;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) {
            strcat(json, ",");
        }
        first = 0;
        
        const char *name = (const char*)sqlite3_column_text(stmt, 1);
        const char *type = (const char*)sqlite3_column_text(stmt, 2);
        int notnull = sqlite3_column_int(stmt, 3);
        const char *dflt_value = (const char*)sqlite3_column_text(stmt, 4);
        int pk = sqlite3_column_int(stmt, 5);
        
        char item[512];
        snprintf(item, sizeof(item), 
                "{\"name\":\"%s\",\"type\":\"%s\",\"notnull\":%d,\"default\":\"%s\",\"primary_key\":%d}",
                name ? name : "", 
                type ? type : "", 
                notnull,
                dflt_value ? dflt_value : "",
                pk);
        
        if (strlen(json) + strlen(item) < 8192) {
            strcat(json, item);
        }
    }
    
    strcat(json, "]}");
    sqlite3_finalize(stmt);
    
    return json;
}

void handle_request(int client_socket, HttpRequest req, sqlite3 *db) {
    printf("[%s] %s\n", req.method, req.path);
    
    HttpResponse res = {0};
    
    if (strncmp(req.path, "/images/", 8) == 0) {
        char filepath[512];
        snprintf(filepath, sizeof(filepath), "../../front%s", req.path);
        
        const char *content_type = "image/jpeg";
        const char *ext = strrchr(req.path, '.');
        if (ext) {
            if (strcmp(ext, ".png") == 0) content_type = "image/png";
            else if (strcmp(ext, ".gif") == 0) content_type = "image/gif";
            else if (strcmp(ext, ".jpg") == 0 || strcmp(ext, ".jpeg") == 0) content_type = "image/jpeg";
            else if (strcmp(ext, ".webp") == 0) content_type = "image/webp";
        }
        
        if (!send_file(client_socket, filepath, content_type)) {
            snprintf(filepath, sizeof(filepath), "../../front/images/default.jpg");
            send_file(client_socket, filepath, "image/jpeg");
        }
        return;
    }
    
    if (strcmp(req.path, "/") == 0 || strcmp(req.path, "/index.html") == 0) {
        if (!send_file(client_socket, "../../front/index.html", "text/html")) {
            res.status_code = 404;
            res.content = strdup("{\"error\":\"File not found\"}");
            res.content_length = strlen(res.content);
            strcpy(res.content_type, "application/json");
            
            char *response = create_http_response(res);
            if (response) {
                send(client_socket, response, strlen(response), 0);
                free(response);
            }
            free(res.content);
        }
        return;
    }
    
    if (strncmp(req.path, "/api/", 5) == 0) {
        if (strcmp(req.path, "/api/products") == 0 && strcmp(req.method, "GET") == 0) {
            char *json = get_products_json(db);
            res.status_code = 200;
            res.content = json;
            res.content_length = strlen(json);
            strcpy(res.content_type, "application/json");
        }
        else if (strncmp(req.path, "/api/search", 11) == 0 && strcmp(req.method, "GET") == 0) {
            char *query = NULL;
            
            parse_search_params(req.path, &query);
            
            if (query && strlen(query) > 0) {
                char *json = universal_search_json(db, query);
                res.status_code = 200;
                res.content = json;
                res.content_length = strlen(json);
            } else {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Укажите поисковый запрос\"}");
                res.content_length = strlen(res.content);
            }
            
            if (query) free(query);
            
            strcpy(res.content_type, "application/json");
        }
        else if (strcmp(req.path, "/api/categories") == 0 && strcmp(req.method, "GET") == 0) {
            char *json = get_categories_json(db);
            res.status_code = 200;
            res.content = json;
            res.content_length = strlen(json);
            strcpy(res.content_type, "application/json");
        }
        else if (strcmp(req.path, "/api/brands") == 0 && strcmp(req.method, "GET") == 0) {
            char *json = get_brands_json(db);
            res.status_code = 200;
            res.content = json;
            res.content_length = strlen(json);
            strcpy(res.content_type, "application/json");
        }
        else if (strcmp(req.path, "/api/admin/users") == 0 && strcmp(req.method, "GET") == 0) {
            char *json = get_users_json(db);
            res.status_code = 200;
            res.content = json;
            res.content_length = strlen(json);
            strcpy(res.content_type, "application/json");
        }
        else if (strcmp(req.path, "/api/admin/stats") == 0 && strcmp(req.method, "GET") == 0) {
            char *json = get_db_stats_json(db);
            res.status_code = 200;
            res.content = json;
            res.content_length = strlen(json);
            strcpy(res.content_type, "application/json");
        }
        else if (strcmp(req.path, "/api/admin/orders") == 0 && strcmp(req.method, "GET") == 0) {
            char *json = get_orders_json(db);
            res.status_code = 200;
            res.content = json;
            res.content_length = strlen(json);
            strcpy(res.content_type, "application/json");
        }
        else if (strncmp(req.path, "/api/user/cart", 14) == 0 && strcmp(req.method, "GET") == 0) {
            int user_id = 0;
            
            if (strstr(req.path, "?user_id=") != NULL) {
                const char *user_param = strstr(req.path, "?user_id=");
                if (user_param) {
                    user_param += strlen("?user_id=");
                    user_id = atoi(user_param);
                }
            }
            
            if (user_id <= 0) {
                res.status_code = 401;
                res.content = strdup("{\"error\":\"Требуется авторизация\"}");
                res.content_length = strlen(res.content);
            } else {
                char *json = get_user_cart_json(db, user_id);
                res.status_code = 200;
                res.content = json;
                res.content_length = strlen(json);
            }
            strcpy(res.content_type, "application/json");
        }
        else if (strcmp(req.path, "/api/user/cart/add") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                int user_id = 0;
                int product_id = 0;
                int quantity = 1;
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "user_id") == 0) {
                            user_id = atoi(value);
                        } else if (strcmp(key, "product_id") == 0) {
                            product_id = atoi(value);
                        } else if (strcmp(key, "quantity") == 0) {
                            quantity = atoi(value);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (user_id <= 0 || product_id <= 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Неверные параметры\"}");
                    res.content_length = strlen(res.content);
                } else if (quantity <= 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Количество должно быть больше 0\"}");
                    res.content_length = strlen(res.content);
                } else {
                    // Проверяем наличие товара на складе
                    sqlite3_stmt *stmt;
                    const char *check_sql = "SELECT total_quantity, name, price FROM products WHERE id = ?";
                    
                    if (sqlite3_prepare_v2(db, check_sql, -1, &stmt, NULL) == SQLITE_OK) {
                        sqlite3_bind_int(stmt, 1, product_id);
                        
                        if (sqlite3_step(stmt) != SQLITE_ROW) {
                            sqlite3_finalize(stmt);
                            res.status_code = 404;
                            res.content = strdup("{\"error\":\"Товар не найден\"}");
                            res.content_length = strlen(res.content);
                        } else {
                            int available_quantity = sqlite3_column_int(stmt, 0);
                            sqlite3_finalize(stmt);
                            
                            if (available_quantity < quantity) {
                                res.status_code = 400;
                                char response[512];
                                snprintf(response, sizeof(response), 
                                        "{\"error\":\"Недостаточно товара на складе. Доступно: %d шт.\"}", 
                                        available_quantity);
                                res.content = strdup(response);
                                res.content_length = strlen(response);
                            } else {
                                // Проверяем, есть ли уже товар в корзине
                                const char *check_cart_sql = "SELECT id, quantity FROM cards WHERE user_id = ? AND product_id = ?";
                                if (sqlite3_prepare_v2(db, check_cart_sql, -1, &stmt, NULL) == SQLITE_OK) {
                                    sqlite3_bind_int(stmt, 1, user_id);
                                    sqlite3_bind_int(stmt, 2, product_id);
                                    
                                    if (sqlite3_step(stmt) == SQLITE_ROW) {
                                        // Товар уже в корзине - обновляем количество
                                        int cart_id = sqlite3_column_int(stmt, 0);
                                        int existing_quantity = sqlite3_column_int(stmt, 1);
                                        sqlite3_finalize(stmt);
                                        
                                        int new_quantity = existing_quantity + quantity;
                                        if (available_quantity < new_quantity) {
                                            res.status_code = 400;
                                            char response[512];
                                            snprintf(response, sizeof(response), 
                                                    "{\"error\":\"Недостаточно товара на складе. Доступно: %d шт. (в корзине уже: %d шт.)\"}", 
                                                    available_quantity, existing_quantity);
                                            res.content = strdup(response);
                                            res.content_length = strlen(response);
                                        } else {
                                            const char *update_sql = "UPDATE cards SET quantity = ? WHERE id = ?";
                                            if (sqlite3_prepare_v2(db, update_sql, -1, &stmt, NULL) == SQLITE_OK) {
                                                sqlite3_bind_int(stmt, 1, new_quantity);
                                                sqlite3_bind_int(stmt, 2, cart_id);
                                                
                                                if (sqlite3_step(stmt) == SQLITE_DONE) {
                                                    res.status_code = 200;
                                                    res.content = strdup("{\"message\":\"Количество товара обновлено в корзине\"}");
                                                    res.content_length = strlen(res.content);
                                                } else {
                                                    res.status_code = 500;
                                                    res.content = strdup("{\"error\":\"Ошибка обновления корзины\"}");
                                                    res.content_length = strlen(res.content);
                                                }
                                                sqlite3_finalize(stmt);
                                            } else {
                                                res.status_code = 500;
                                                res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                                                res.content_length = strlen(res.content);
                                            }
                                        }
                                    } else {
                                        sqlite3_finalize(stmt);
                                        // Товара нет в корзине - добавляем новый
                                        const char *insert_sql = "INSERT INTO cards (user_id, product_id, quantity) VALUES (?, ?, ?)";
                                        if (sqlite3_prepare_v2(db, insert_sql, -1, &stmt, NULL) == SQLITE_OK) {
                                            sqlite3_bind_int(stmt, 1, user_id);
                                            sqlite3_bind_int(stmt, 2, product_id);
                                            sqlite3_bind_int(stmt, 3, quantity);
                                            
                                            if (sqlite3_step(stmt) == SQLITE_DONE) {
                                                res.status_code = 201;
                                                res.content = strdup("{\"message\":\"Товар добавлен в корзину\"}");
                                                res.content_length = strlen(res.content);
                                            } else {
                                                res.status_code = 500;
                                                res.content = strdup("{\"error\":\"Ошибка добавления в корзину\"}");
                                                res.content_length = strlen(res.content);
                                            }
                                            sqlite3_finalize(stmt);
                                        } else {
                                            res.status_code = 500;
                                            res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                                            res.content_length = strlen(res.content);
                                        }
                                    }
                                } else {
                                    res.status_code = 500;
                                    res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                                    res.content_length = strlen(res.content);
                                }
                            }
                        }
                    } else {
                        res.status_code = 500;
                        res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/user/cart/remove") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                int cart_id = 0;
                int user_id = 0;
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "cart_id") == 0) {
                            cart_id = atoi(value);
                        } else if (strcmp(key, "user_id") == 0) {
                            user_id = atoi(value);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (cart_id <= 0 || user_id <= 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Неверные параметры\"}");
                    res.content_length = strlen(res.content);
                } else {
                    // Удаляем товар из корзины
                    sqlite3_stmt *stmt;
                    const char *sql = "DELETE FROM cards WHERE id = ? AND user_id = ?";
                    
                    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
                        sqlite3_bind_int(stmt, 1, cart_id);
                        sqlite3_bind_int(stmt, 2, user_id);
                        
                        if (sqlite3_step(stmt) == SQLITE_DONE) {
                            int changes = sqlite3_changes(db);
                            if (changes > 0) {
                                res.status_code = 200;
                                res.content = strdup("{\"message\":\"Товар удален из корзины\"}");
                            } else {
                                res.status_code = 404;
                                res.content = strdup("{\"error\":\"Товар в корзине не найден\"}");
                            }
                            res.content_length = strlen(res.content);
                        } else {
                            res.status_code = 500;
                            res.content = strdup("{\"error\":\"Ошибка удаления из корзины\"}");
                            res.content_length = strlen(res.content);
                        }
                        sqlite3_finalize(stmt);
                    } else {
                        res.status_code = 500;
                        res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/user/order/create") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                int user_id = 0;
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "user_id") == 0) {
                            user_id = atoi(value);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (user_id <= 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Неверный ID пользователя\"}");
                    res.content_length = strlen(res.content);
                } else {
                    // Получаем все товары из корзины пользователя
                    sqlite3_stmt *stmt;
                    const char *get_cart_sql = "SELECT c.id, c.product_id, c.quantity, p.name, p.price, p.total_quantity "
                                              "FROM cards c "
                                              "JOIN products p ON c.product_id = p.id "
                                              "WHERE c.user_id = ?";
                    
                    if (sqlite3_prepare_v2(db, get_cart_sql, -1, &stmt, NULL) != SQLITE_OK) {
                        res.status_code = 500;
                        res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                        res.content_length = strlen(res.content);
                        strcpy(res.content_type, "application/json");
                    } else {
                        sqlite3_bind_int(stmt, 1, user_id);
                        
                        int order_count = 0;
                        int error = 0;
                        
                        // Начинаем транзакцию
                        sqlite3_exec(db, "BEGIN TRANSACTION", 0, 0, 0);
                        
                        int has_items = 0;
                        while (sqlite3_step(stmt) == SQLITE_ROW && !error) {
                            has_items = 1;
                            int cart_id = sqlite3_column_int(stmt, 0);
                            int product_id = sqlite3_column_int(stmt, 1);
                            int quantity = sqlite3_column_int(stmt, 2);
                            const char *product_name = (const char*)sqlite3_column_text(stmt, 3);
                            double price = sqlite3_column_double(stmt, 4);
                            int available_quantity = sqlite3_column_int(stmt, 5);
                            
                            // Проверяем, достаточно ли товара на складе
                            if (available_quantity < quantity) {
                                error = 1;
                                res.status_code = 400;
                                char response[512];
                                snprintf(response, sizeof(response), 
                                        "{\"error\":\"Недостаточно товара '%s' на складе. Доступно: %d шт., требуется: %d шт.\"}", 
                                        product_name, available_quantity, quantity);
                                res.content = strdup(response);
                                res.content_length = strlen(response);
                            } else {
                                // Создаем заказ
                                const char *insert_order_sql = "INSERT INTO orders (cart_id, user_id, product_id, product_name, quantity, total_price, status) VALUES (?, ?, ?, ?, ?, ?, 'pending')";
                                sqlite3_stmt *order_stmt;
                                
                                if (sqlite3_prepare_v2(db, insert_order_sql, -1, &order_stmt, NULL) == SQLITE_OK) {
                                    double total_price_value = price * quantity;
                                    
                                    sqlite3_bind_int(order_stmt, 1, cart_id);
                                    sqlite3_bind_int(order_stmt, 2, user_id);
                                    sqlite3_bind_int(order_stmt, 3, product_id);
                                    sqlite3_bind_text(order_stmt, 4, product_name, -1, SQLITE_STATIC);
                                    sqlite3_bind_int(order_stmt, 5, quantity);
                                    sqlite3_bind_double(order_stmt, 6, total_price_value);
                                    
                                    if (sqlite3_step(order_stmt) != SQLITE_DONE) {
                                        error = 1;
                                        res.status_code = 500;
                                        res.content = strdup("{\"error\":\"Ошибка создания заказа\"}");
                                        res.content_length = strlen(res.content);
                                    } else {
                                        // Обновляем количество товара на складе
                                        const char *update_product_sql = "UPDATE products SET total_quantity = total_quantity - ? WHERE id = ?";
                                        sqlite3_stmt *update_stmt;
                                        
                                        if (sqlite3_prepare_v2(db, update_product_sql, -1, &update_stmt, NULL) == SQLITE_OK) {
                                            sqlite3_bind_int(update_stmt, 1, quantity);
                                            sqlite3_bind_int(update_stmt, 2, product_id);
                                            
                                            if (sqlite3_step(update_stmt) != SQLITE_DONE) {
                                                error = 1;
                                                res.status_code = 500;
                                                res.content = strdup("{\"error\":\"Ошибка обновления количества товара\"}");
                                                res.content_length = strlen(res.content);
                                            } else {
                                                order_count++;
                                            }
                                            sqlite3_finalize(update_stmt);
                                        } else {
                                            error = 1;
                                            res.status_code = 500;
                                            res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                                            res.content_length = strlen(res.content);
                                        }
                                    }
                                    sqlite3_finalize(order_stmt);
                                } else {
                                    error = 1;
                                    res.status_code = 500;
                                    res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                                    res.content_length = strlen(res.content);
                                }
                            }
                        }
                        sqlite3_finalize(stmt);
                        
                        if (!has_items) {
                            error = 1;
                            res.status_code = 400;
                            res.content = strdup("{\"error\":\"Корзина пуста\"}");
                            res.content_length = strlen(res.content);
                        }
                        
                        if (!error) {
                            // Удаляем товары из корзины
                            const char *clear_cart_sql = "DELETE FROM cards WHERE user_id = ?";
                            if (sqlite3_prepare_v2(db, clear_cart_sql, -1, &stmt, NULL) == SQLITE_OK) {
                                sqlite3_bind_int(stmt, 1, user_id);
                                
                                if (sqlite3_step(stmt) != SQLITE_DONE) {
                                    error = 1;
                                    res.status_code = 500;
                                    res.content = strdup("{\"error\":\"Ошибка очистки корзины\"}");
                                    res.content_length = strlen(res.content);
                                }
                                sqlite3_finalize(stmt);
                            }
                        }
                        
                        if (!error) {
                            // Подтверждаем транзакцию
                            sqlite3_exec(db, "COMMIT", 0, 0, 0);
                            
                            if (order_count > 0) {
                                res.status_code = 201;
                                char response[512];
                                snprintf(response, sizeof(response), 
                                        "{\"message\":\"Заказ создан успешно. Оформлено товаров: %d\"}", order_count);
                                res.content = strdup(response);
                                res.content_length = strlen(response);
                            }
                        } else {
                            // Откатываем транзакцию
                            sqlite3_exec(db, "ROLLBACK", 0, 0, 0);
                        }
                    }
                    strcpy(res.content_type, "application/json");
                }
            }
        }
        else if (strncmp(req.path, "/api/user/orders", 16) == 0 && strcmp(req.method, "GET") == 0) {
            int user_id = 0;
            
            if (strstr(req.path, "?user_id=") != NULL) {
                const char *user_param = strstr(req.path, "?user_id=");
                if (user_param) {
                    user_param += strlen("?user_id=");
                    user_id = atoi(user_param);
                }
            }
            
            if (user_id <= 0) {
                res.status_code = 401;
                res.content = strdup("{\"error\":\"Требуется авторизация\"}");
                res.content_length = strlen(res.content);
            } else {
                char *json = get_user_orders_json(db, user_id);
                res.status_code = 200;
                res.content = json;
                res.content_length = strlen(json);
            }
            strcpy(res.content_type, "application/json");
        }
        else if (strcmp(req.path, "/api/admin/create-user") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char login[100] = {0};
                char password[100] = {0};
                char role[10] = {0};
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "login") == 0) {
                            strncpy(login, value, 99);
                        } else if (strcmp(key, "password") == 0) {
                            strncpy(password, value, 99);
                        } else if (strcmp(key, "role") == 0) {
                            strncpy(role, value, 9);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (strlen(login) == 0 || strlen(password) == 0 || strlen(role) == 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Все поля обязательны\"}");
                    res.content_length = strlen(res.content);
                } else if (strlen(login) < 3) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Логин должен содержать не менее 3 символов\"}");
                    res.content_length = strlen(res.content);
                } else if (strlen(password) < 6) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Пароль должен содержать не менее 6 символов\"}");
                    res.content_length = strlen(res.content);
                } else {
                    if (strcmp(role, "u") != 0 && strcmp(role, "s") != 0 && 
                        strcmp(role, "a") != 0 && strcmp(role, "o") != 0) {
                        res.status_code = 400;
                        res.content = strdup("{\"error\":\"Недопустимая роль пользователя\"}");
                        res.content_length = strlen(res.content);
                    } else {
                        char *result = create_user_with_role(db, login, password, role);
                        if (result && strcmp(result, "success") == 0) {
                            res.status_code = 201;
                            res.content = strdup("{\"message\":\"Пользователь успешно создан\"}");
                            res.content_length = strlen(res.content);
                        } else {
                            res.status_code = 400;
                            char response[512];
                            snprintf(response, sizeof(response), "{\"error\":\"%s\"}", result ? result : "Неизвестная ошибка");
                            res.content = strdup(response);
                            res.content_length = strlen(response);
                        }
                        if (result) free(result);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/change-role") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                int user_id = 0;
                char role[10] = {0};
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "user_id") == 0) {
                            user_id = atoi(value);
                        } else if (strcmp(key, "role") == 0) {
                            strncpy(role, value, 9);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (user_id <= 0 || strlen(role) == 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Неверные параметры\"}");
                    res.content_length = strlen(res.content);
                } else if (strcmp(role, "u") != 0 && strcmp(role, "s") != 0 && 
                          strcmp(role, "a") != 0 && strcmp(role, "o") != 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Недопустимая роль\"}");
                    res.content_length = strlen(res.content);
                } else {
                    sqlite3_stmt *stmt;
                    const char *sql = "UPDATE users SET role = ? WHERE id = ?";
                    
                    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
                        sqlite3_bind_text(stmt, 1, role, -1, SQLITE_STATIC);
                        sqlite3_bind_int(stmt, 2, user_id);
                        
                        if (sqlite3_step(stmt) == SQLITE_DONE) {
                            res.status_code = 200;
                            res.content = strdup("{\"message\":\"Роль успешно изменена\"}");
                            res.content_length = strlen(res.content);
                        } else {
                            res.status_code = 500;
                            res.content = strdup("{\"error\":\"Ошибка обновления роли\"}");
                            res.content_length = strlen(res.content);
                        }
                        sqlite3_finalize(stmt);
                    } else {
                        res.status_code = 500;
                        res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/toggle-user") == 0 && strcmp(req.method, "POST") == 0) {
            // Блокировка/разблокировка пользователя (администратор безопасности)
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                int user_id = 0;
                int active = 0;
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "user_id") == 0) {
                            user_id = atoi(value);
                        } else if (strcmp(key, "active") == 0) {
                            active = atoi(value);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (user_id <= 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Неверный ID пользователя\"}");
                    res.content_length = strlen(res.content);
                } else {
                    sqlite3_stmt *stmt;
                    
                    if (active) {
                        // Разблокировка - убираем префикс '_'
                        const char *sql = "UPDATE users SET role = SUBSTR(role, 2) WHERE id = ? AND role LIKE '_%'";
                        if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
                            sqlite3_bind_int(stmt, 1, user_id);
                            
                            if (sqlite3_step(stmt) == SQLITE_DONE) {
                                int changes = sqlite3_changes(db);
                                if (changes > 0) {
                                    res.status_code = 200;
                                    res.content = strdup("{\"message\":\"Пользователь разблокирован\"}");
                                } else {
                                    res.status_code = 404;
                                    res.content = strdup("{\"error\":\"Пользователь не найден или не заблокирован\"}");
                                }
                                res.content_length = strlen(res.content);
                            } else {
                                res.status_code = 500;
                                res.content = strdup("{\"error\":\"Ошибка разблокировки пользователя\"}");
                                res.content_length = strlen(res.content);
                            }
                            sqlite3_finalize(stmt);
                        } else {
                            res.status_code = 500;
                            res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                            res.content_length = strlen(res.content);
                        }
                    } else {
                        // Блокировка - добавляем префикс '_'
                        const char *sql = "UPDATE users SET role = '_' || role WHERE id = ? AND role NOT LIKE '_%'";
                        if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
                            sqlite3_bind_int(stmt, 1, user_id);
                            
                            if (sqlite3_step(stmt) == SQLITE_DONE) {
                                int changes = sqlite3_changes(db);
                                if (changes > 0) {
                                    res.status_code = 200;
                                    res.content = strdup("{\"message\":\"Пользователь заблокирован\"}");
                                } else {
                                    res.status_code = 404;
                                    res.content = strdup("{\"error\":\"Пользователь не найден или уже заблокирован\"}");
                                }
                                res.content_length = strlen(res.content);
                            } else {
                                res.status_code = 500;
                                res.content = strdup("{\"error\":\"Ошибка блокировки пользователя\"}");
                                res.content_length = strlen(res.content);
                            }
                            sqlite3_finalize(stmt);
                        } else {
                            res.status_code = 500;
                            res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                            res.content_length = strlen(res.content);
                        }
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/tables") == 0 && strcmp(req.method, "GET") == 0) {
            // Получение списка таблиц (администратор БД)
            char *json = get_tables_json(db);
            res.status_code = 200;
            res.content = json;
            res.content_length = strlen(json);
            strcpy(res.content_type, "application/json");
        }
        else if (strncmp(req.path, "/api/admin/table-info/", 22) == 0 && strcmp(req.method, "GET") == 0) {
            // Получение информации о таблице (администратор БД)
            const char *table_name = req.path + 22;
            
            if (strlen(table_name) == 0) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Укажите имя таблицы\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char *json = get_table_info_json(db, table_name);
                res.status_code = 200;
                res.content = json;
                res.content_length = strlen(json);
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/optimize") == 0 && strcmp(req.method, "POST") == 0) {
            // Оптимизация БД (администратор БД и оператор)
            char *err_msg = NULL;
            int rc = sqlite3_exec(db, "VACUUM;", NULL, NULL, &err_msg);
            
            if (rc != SQLITE_OK) {
                res.status_code = 500;
                char response[512];
                snprintf(response, sizeof(response), "{\"error\":\"Ошибка оптимизации БД: %s\"}", err_msg ? err_msg : "Unknown error");
                res.content = strdup(response);
                res.content_length = strlen(response);
                if (err_msg) sqlite3_free(err_msg);
            } else {
                res.status_code = 200;
                res.content = strdup("{\"message\":\"База данных оптимизирована\"}");
                res.content_length = strlen(res.content);
            }
            strcpy(res.content_type, "application/json");
        }
        else if (strcmp(req.path, "/api/admin/create-table") == 0 && strcmp(req.method, "POST") == 0) {
            // Создание новой таблицы (администратор БД)
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char table_name[100] = {0};
                char table_sql[1024] = {0};
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        // Декодируем URL-кодированные символы
                        char *decoded = url_decode(value);
                        if (decoded) {
                            if (strcmp(key, "name") == 0) {
                                strncpy(table_name, decoded, 99);
                            } else if (strcmp(key, "sql") == 0) {
                                strncpy(table_sql, decoded, 1023);
                            }
                            free(decoded);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (strlen(table_name) == 0 || strlen(table_sql) == 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Укажите имя таблицы и SQL-запрос\"}");
                    res.content_length = strlen(res.content);
                } else {
                    char *err_msg = NULL;
                    int rc = sqlite3_exec(db, table_sql, NULL, NULL, &err_msg);
                    
                    if (rc != SQLITE_OK) {
                        res.status_code = 400;
                        char response[512];
                        snprintf(response, sizeof(response), "{\"error\":\"Ошибка создания таблицы: %s\"}", err_msg ? err_msg : "Unknown error");
                        res.content = strdup(response);
                        res.content_length = strlen(response);
                        if (err_msg) sqlite3_free(err_msg);
                    } else {
                        res.status_code = 201;
                        res.content = strdup("{\"message\":\"Таблица успешно создана\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/drop-table") == 0 && strcmp(req.method, "POST") == 0) {
            // Удаление таблицы (администратор БД)
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char table_name[100] = {0};
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *decoded = url_decode(value);
                        if (decoded) {
                            if (strcmp(key, "name") == 0) {
                                strncpy(table_name, decoded, 99);
                            }
                            free(decoded);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (strlen(table_name) == 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Укажите имя таблицы\"}");
                    res.content_length = strlen(res.content);
                } else {
                    char sql[512];
                    snprintf(sql, sizeof(sql), "DROP TABLE IF EXISTS %s;", table_name);
                    
                    char *err_msg = NULL;
                    int rc = sqlite3_exec(db, sql, NULL, NULL, &err_msg);
                    
                    if (rc != SQLITE_OK) {
                        res.status_code = 400;
                        char response[512];
                        snprintf(response, sizeof(response), "{\"error\":\"Ошибка удаления таблицы: %s\"}", err_msg ? err_msg : "Unknown error");
                        res.content = strdup(response);
                        res.content_length = strlen(response);
                        if (err_msg) sqlite3_free(err_msg);
                    } else {
                        res.status_code = 200;
                        res.content = strdup("{\"message\":\"Таблица успешно удалена\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/dump") == 0 && strcmp(req.method, "POST") == 0) {
            char *filename = NULL;
            char default_filename[] = "magazine_dump.sql";
            char *query_start = strchr(req.path, '?');
            if (query_start) {
                char *filename_param = strstr(query_start, "filename=");
                if (filename_param) {
                    filename_param += 9;
                    char *end = filename_param;
                    while (*end && *end != ' ' && *end != '&') {
                        end++;
                    }
                    size_t len = end - filename_param;
                    if (len > 0) {
                        filename = malloc(len + 1);
                        strncpy(filename, filename_param, len);
                        filename[len] = '\0';
                        
                        char *decoded = url_decode(filename);
                        if (decoded) {
                            free(filename);
                            filename = decoded;
                        }
                    }
                }
            }
            
            if (!filename) {
                filename = strdup(default_filename);
            }
            
            char command[512];
            snprintf(command, sizeof(command), "sqlite3 ../magazine.db .dump > %s", filename);
            
            int result = system(command);
            
            if (result == 0) {
                char response[512];
                snprintf(response, sizeof(response), "{\"message\":\"Дамп создан\", \"filename\":\"%s\"}", filename);
                res.status_code = 200;
                res.content = strdup(response);
                res.content_length = strlen(response);
            } else {
                res.status_code = 500;
                res.content = strdup("{\"error\":\"Ошибка создания дампа\"}");
                res.content_length = strlen(res.content);
            }
            
            free(filename);
            strcpy(res.content_type, "application/json");
        }
        else if (strcmp(req.path, "/api/admin/add-category") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char name[100] = {0};
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "name") == 0) {
                            strncpy(name, value, 99);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (strlen(name) == 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Название категории обязательно\"}");
                    res.content_length = strlen(res.content);
                } else {
                    sqlite3_stmt *stmt;
                    const char *sql = "INSERT INTO categories (name) VALUES (?)";
                    
                    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
                        sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
                        
                        if (sqlite3_step(stmt) == SQLITE_DONE) {
                            res.status_code = 200;
                            res.content = strdup("{\"message\":\"Категория успешно добавлена\"}");
                            res.content_length = strlen(res.content);
                        } else {
                            res.status_code = 500;
                            res.content = strdup("{\"error\":\"Ошибка добавления категории\"}");
                            res.content_length = strlen(res.content);
                        }
                        sqlite3_finalize(stmt);
                    } else {
                        res.status_code = 500;
                        res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/delete-category") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char name[100] = {0};
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "name") == 0) {
                            strncpy(name, value, 99);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (strlen(name) == 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Название категории обязательно\"}");
                    res.content_length = strlen(res.content);
                } else {
                    sqlite3_stmt *stmt;
                    const char *sql = "DELETE FROM categories WHERE name = ?";
                    
                    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
                        sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
                        
                        if (sqlite3_step(stmt) == SQLITE_DONE) {
                            int changes = sqlite3_changes(db);
                            if (changes > 0) {
                                res.status_code = 200;
                                res.content = strdup("{\"message\":\"Категория успешно удалена\"}");
                            } else {
                                res.status_code = 404;
                                res.content = strdup("{\"error\":\"Категория не найдена\"}");
                            }
                            res.content_length = strlen(res.content);
                        } else {
                            res.status_code = 500;
                            res.content = strdup("{\"error\":\"Ошибка удаления категории\"}");
                            res.content_length = strlen(res.content);
                        }
                        sqlite3_finalize(stmt);
                    } else {
                        res.status_code = 500;
                        res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/add-product") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char article[100] = {0};
                char name[200] = {0};
                char brand[100] = {0};
                char description[500] = {0};
                char price_str[50] = {0};
                char category_id_str[20] = {0};
                char total_quantity_str[20] = {0};
                char image_url[255] = {0};
                
                double price = 0;
                int category_id = 0;
                int total_quantity = 0;
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "article") == 0) strncpy(article, value, 99);
                        else if (strcmp(key, "name") == 0) strncpy(name, value, 199);
                        else if (strcmp(key, "brand") == 0) strncpy(brand, value, 99);
                        else if (strcmp(key, "description") == 0) strncpy(description, value, 499);
                        else if (strcmp(key, "price") == 0) strncpy(price_str, value, 49);
                        else if (strcmp(key, "category_id") == 0) strncpy(category_id_str, value, 19);
                        else if (strcmp(key, "total_quantity") == 0) strncpy(total_quantity_str, value, 19);
                        else if (strcmp(key, "image_url") == 0) strncpy(image_url, value, 254);
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                price = atof(price_str);
                category_id = atoi(category_id_str);
                total_quantity = atoi(total_quantity_str);
                
                if (strlen(article) == 0 || strlen(name) == 0 || price <= 0 || category_id <= 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Заполните обязательные поля\"}");
                    res.content_length = strlen(res.content);
                } else {
                    sqlite3_stmt *stmt;
                    const char *sql = "INSERT INTO products (article, name, brand, description, price, category_id, total_quantity, image_url) VALUES (?, ?, ?, ?, ?, ?, ?, ?)";
                    
                    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
                        sqlite3_bind_text(stmt, 1, article, -1, SQLITE_STATIC);
                        sqlite3_bind_text(stmt, 2, name, -1, SQLITE_STATIC);
                        sqlite3_bind_text(stmt, 3, strlen(brand) > 0 ? brand : NULL, -1, SQLITE_STATIC);
                        sqlite3_bind_text(stmt, 4, strlen(description) > 0 ? description : NULL, -1, SQLITE_STATIC);
                        sqlite3_bind_double(stmt, 5, price);
                        sqlite3_bind_int(stmt, 6, category_id);
                        sqlite3_bind_int(stmt, 7, total_quantity);
                        sqlite3_bind_text(stmt, 8, strlen(image_url) > 0 ? image_url : "default.jpg", -1, SQLITE_STATIC);
                        
                        if (sqlite3_step(stmt) == SQLITE_DONE) {
                            res.status_code = 200;
                            res.content = strdup("{\"message\":\"Товар успешно добавлен\"}");
                            res.content_length = strlen(res.content);
                        } else {
                            res.status_code = 500;
                            res.content = strdup("{\"error\":\"Ошибка добавления товара\"}");
                            res.content_length = strlen(res.content);
                        }
                        sqlite3_finalize(stmt);
                    } else {
                        res.status_code = 500;
                        res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/delete-product") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char product_name[200] = {0};
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "product_name") == 0) {
                            strncpy(product_name, value, 199);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (strlen(product_name) == 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Название товара обязательно\"}");
                    res.content_length = strlen(res.content);
                } else {
                    sqlite3_stmt *stmt;
                    const char *sql = "DELETE FROM products WHERE name = ?";
                    
                    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
                        sqlite3_bind_text(stmt, 1, product_name, -1, SQLITE_STATIC);
                        
                        if (sqlite3_step(stmt) == SQLITE_DONE) {
                            int changes = sqlite3_changes(db);
                            if (changes > 0) {
                                res.status_code = 200;
                                char response[512];
                                snprintf(response, sizeof(response), "{\"message\":\"Товар '%s' успешно удален\"}", product_name);
                                res.content = strdup(response);
                                res.content_length = strlen(response);
                            } else {
                                res.status_code = 404;
                                res.content = strdup("{\"error\":\"Товар не найден\"}");
                                res.content_length = strlen(res.content);
                            }
                        } else {
                            res.status_code = 500;
                            res.content = strdup("{\"error\":\"Ошибка удаления товара\"}");
                            res.content_length = strlen(res.content);
                        }
                        sqlite3_finalize(stmt);
                    } else {
                        res.status_code = 500;
                        res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/update-order-status") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char order_id_str[20] = {0};
                char status[20] = {0};
                int order_id = 0;
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "order_id") == 0) {
                            strncpy(order_id_str, value, 19);
                            order_id = atoi(order_id_str);
                        } else if (strcmp(key, "status") == 0) {
                            strncpy(status, value, 19);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (order_id <= 0 || strlen(status) == 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Неверные параметры\"}");
                    res.content_length = strlen(res.content);
                } else if (strcmp(status, "pending") != 0 && strcmp(status, "processing") != 0 &&
                          strcmp(status, "shipped") != 0 && strcmp(status, "delivered") != 0 &&
                          strcmp(status, "cancelled") != 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Недопустимый статус\"}");
                    res.content_length = strlen(res.content);
                } else {
                    sqlite3_stmt *stmt;
                    const char *sql = "UPDATE orders SET status = ? WHERE id = ?";
                    
                    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
                        sqlite3_bind_text(stmt, 1, status, -1, SQLITE_STATIC);
                        sqlite3_bind_int(stmt, 2, order_id);
                        
                        if (sqlite3_step(stmt) == SQLITE_DONE) {
                            int changes = sqlite3_changes(db);
                            if (changes > 0) {
                                res.status_code = 200;
                                res.content = strdup("{\"message\":\"Статус заказа обновлен\"}");
                            } else {
                                res.status_code = 404;
                                res.content = strdup("{\"error\":\"Заказ не найден\"}");
                            }
                            res.content_length = strlen(res.content);
                        } else {
                            res.status_code = 500;
                            res.content = strdup("{\"error\":\"Ошибка обновления статуса\"}");
                            res.content_length = strlen(res.content);
                        }
                        sqlite3_finalize(stmt);
                    } else {
                        res.status_code = 500;
                        res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/admin/delete-order") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char order_id_str[20] = {0};
                int order_id = 0;
                
                char *body_copy = strdup(req.body);
                char *token = strtok(body_copy, "&");
                while (token != NULL) {
                    char *key = token;
                    char *value = strchr(token, '=');
                    if (value) {
                        *value = '\0';
                        value++;
                        
                        char *p = value;
                        while (*p) {
                            if (*p == '+') *p = ' ';
                            p++;
                        }
                        
                        if (strcmp(key, "order_id") == 0) {
                            strncpy(order_id_str, value, 19);
                            order_id = atoi(order_id_str);
                        }
                    }
                    token = strtok(NULL, "&");
                }
                free(body_copy);
                
                if (order_id <= 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Неверный ID заказа\"}");
                    res.content_length = strlen(res.content);
                } else {
                    sqlite3_stmt *stmt;
                    const char *sql = "DELETE FROM orders WHERE id = ?";
                    
                    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
                        sqlite3_bind_int(stmt, 1, order_id);
                        
                        if (sqlite3_step(stmt) == SQLITE_DONE) {
                            int changes = sqlite3_changes(db);
                            if (changes > 0) {
                                res.status_code = 200;
                                res.content = strdup("{\"message\":\"Заказ успешно удален\"}");
                            } else {
                                res.status_code = 404;
                                res.content = strdup("{\"error\":\"Заказ не найден\"}");
                            }
                            res.content_length = strlen(res.content);
                        } else {
                            res.status_code = 500;
                            res.content = strdup("{\"error\":\"Ошибка удаления заказа\"}");
                            res.content_length = strlen(res.content);
                        }
                        sqlite3_finalize(stmt);
                    } else {
                        res.status_code = 500;
                        res.content = strdup("{\"error\":\"Ошибка базы данных\"}");
                        res.content_length = strlen(res.content);
                    }
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/register") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные для регистрации\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char login[100] = {0};
                char password[100] = {0};
                
                parse_form_data(req.body, login, password, 0);
                
                if (strlen(login) == 0 || strlen(password) == 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Все поля обязательны для заполнения\"}");
                    res.content_length = strlen(res.content);
                } else if (strlen(login) < 3) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Логин должен содержать не менее 3 символов\"}");
                    res.content_length = strlen(res.content);
                } else if (strlen(password) < 6) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Пароль должен содержать не менее 6 символов\"}");
                    res.content_length = strlen(res.content);
                } else {
                    char *result = register_user(db, login, password);
                    if (result && strcmp(result, "success") == 0) {
                        res.status_code = 201;
                        res.content = strdup("{\"message\":\"Пользователь успешно зарегистрирован\"}");
                        res.content_length = strlen(res.content);
                    } else {
                        res.status_code = 400;
                        char response[512];
                        snprintf(response, sizeof(response), "{\"error\":\"%s\"}", result ? result : "Неизвестная ошибка");
                        res.content = strdup(response);
                        res.content_length = strlen(response);
                    }
                    if (result) free(result);
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else if (strcmp(req.path, "/api/login") == 0 && strcmp(req.method, "POST") == 0) {
            if (!req.body) {
                res.status_code = 400;
                res.content = strdup("{\"error\":\"Отсутствуют данные для входа\"}");
                res.content_length = strlen(res.content);
                strcpy(res.content_type, "application/json");
            } else {
                char login[100] = {0};
                char password[100] = {0};
                
                parse_form_data(req.body, login, password, 1);
                
                if (strlen(login) == 0 || strlen(password) == 0) {
                    res.status_code = 400;
                    res.content = strdup("{\"error\":\"Логин и пароль обязательны для входа\"}");
                    res.content_length = strlen(res.content);
                } else {
                    int user_id = 0;
                    char *role = NULL;
                    char *result = authenticate_user(db, login, password, &user_id, &role);
                    
                    if (result && strcmp(result, "success") == 0) {
                        res.status_code = 200;
                        char response[512];
                        const char *role_name = "Пользователь";
                        if (role) {
                            if (strcmp(role, "s") == 0) role_name = "Администратор безопасности";
                            else if (strcmp(role, "a") == 0) role_name = "Администратор БД";
                            else if (strcmp(role, "o") == 0) role_name = "Оператор БД";
                        }
                        
                        snprintf(response, sizeof(response), 
                                "{\"message\":\"Вход выполнен успешно\",\"user\":{\"id\":%d,\"login\":\"%s\",\"role\":\"%s\",\"role_name\":\"%s\"}}",
                                user_id, login, role, role_name);
                        res.content = strdup(response);
                        res.content_length = strlen(response);
                        
                        if (role) free(role);
                    } else {
                        if (result && strstr(result, "не найден")) {
                            res.status_code = 404;
                        } else if (result && strstr(result, "Invalid password")) {
                            res.status_code = 401;
                        } else {
                            res.status_code = 400;
                        }
                        
                        char response[512];
                        snprintf(response, sizeof(response), "{\"error\":\"%s\"}", result ? result : "Ошибка аутентификации");
                        res.content = strdup(response);
                        res.content_length = strlen(response);
                    }
                    if (result) free(result);
                }
                strcpy(res.content_type, "application/json");
            }
        }
        else {
            res.status_code = 404;
            res.content = strdup("{\"error\":\"Endpoint not found\"}");
            res.content_length = strlen(res.content);
            strcpy(res.content_type, "application/json");
        }
        
        char *response = create_http_response(res);
        if (response) {
            send(client_socket, response, strlen(response), 0);
            free(response);
        }
        
        if (res.content) {
            free(res.content);
        }
        return;
    }
    
    res.status_code = 404;
    res.content = strdup("{\"error\":\"Not Found\"}");
    res.content_length = strlen(res.content);
    strcpy(res.content_type, "application/json");
    
    char *response = create_http_response(res);
    if (response) {
        send(client_socket, response, strlen(response), 0);
        free(response);
    }
    if (res.content) {
        free(res.content);
    }
}

int main() {
    sqlite3 *db;
    int rc = sqlite3_open("../magazine.db", &db);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "Не удалось открыть базу данных: %s\n", sqlite3_errmsg(db));
        return 1;
    }
    printf("База данных подключена.\n");
    
    rc = sqlite3_exec(db, "PRAGMA foreign_keys = ON;", NULL, NULL, NULL);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "Не удалось включить внешние ключи\n");
    }
    
    int server_socket = socket(AF_INET, SOCK_STREAM, 0);
    if (server_socket < 0) {
        perror("Ошибка создания сокета");
        sqlite3_close(db);
        return 1;
    }
    
    int opt = 1;
    if (setsockopt(server_socket, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("Ошибка setsockopt");
        close(server_socket);
        sqlite3_close(db);
        return 1;
    }
    
    struct sockaddr_in address;
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = INADDR_ANY;
    address.sin_port = htons(PORT);
    
    if (bind(server_socket, (struct sockaddr*)&address, sizeof(address)) < 0) {
        perror("Ошибка bind");
        close(server_socket);
        sqlite3_close(db);
        return 1;
    }
    
    if (listen(server_socket, 10) < 0) {
        perror("Ошибка listen");
        close(server_socket);
        sqlite3_close(db);
        return 1;
    }
    
    printf("Сервер запущен на порту %d\n", PORT);
    printf("Откройте в браузере: http://localhost:%d\n", PORT);
    printf("\nAPI endpoints:\n");
    printf("  GET  /api/products          - список товаров\n");
    printf("  GET  /api/search?q=TS001    - универсальный поиск (по артикулу или названию)\n");
    printf("  GET  /api/categories        - список категорий\n");
    printf("  GET  /api/brands            - список брендов\n");
    printf("  POST /api/register          - регистрация (только роль 'u')\n");
    printf("  POST /api/login             - вход по login\n");
    printf("\nПользовательские endpoints:\n");
    printf("  GET  /api/user/cart?user_id=ID    - получить корзину пользователя\n");
    printf("  POST /api/user/cart/add           - добавить товар в корзину\n");
    printf("  POST /api/user/cart/remove        - удалить товар из корзины\n");
    printf("  POST /api/user/order/create       - оформить заказ из корзины\n");
    printf("  GET  /api/user/orders?user_id=ID  - получить заказы пользователя\n");
    printf("\nАдмин endpoints (по ролям):\n");
    printf("  Администратор безопасности (s):\n");
    printf("    GET  /api/admin/users           - список пользователей\n");
    printf("    POST /api/admin/create-user     - создание пользователя с любой ролью\n");
    printf("    POST /api/admin/change-role     - смена роли пользователя\n");
    printf("    POST /api/admin/toggle-user     - блокировка/разблокировка пользователя\n");
    printf("  Администратор БД (a):\n");
    printf("    GET  /api/admin/tables          - список таблиц\n");
    printf("    GET  /api/admin/table-info/TABLE - информация о таблице\n");
    printf("    POST /api/admin/create-table    - создание новой таблицы\n");
    printf("    POST /api/admin/drop-table      - удаление таблицы\n");
    printf("    POST /api/admin/optimize        - оптимизация БД (VACUUM)\n");
    printf("    POST /api/admin/dump            - создание дампа БД\n");
    printf("    GET  /api/admin/stats           - статистика БД\n");
    printf("  Оператор БД (o):\n");
    printf("    POST /api/admin/optimize        - оптимизация БД (VACUUM)\n");
    printf("    POST /api/admin/add-category    - добавление категории\n");
    printf("    POST /api/admin/delete-category - удаление категории\n");
    printf("    POST /api/admin/add-product     - добавление товара\n");
    printf("    POST /api/admin/delete-product  - удаление товара (по названию)\n");
    printf("    GET  /api/admin/orders          - список заказов\n");
    printf("    POST /api/admin/update-order-status - обновление статуса заказа\n");
    printf("    POST /api/admin/delete-order    - удаление заказа\n");
    printf("  Общие для всех админов:\n");
    printf("    GET  /api/admin/orders          - просмотр заказов\n");
    printf("    GET  /images/*.jpg              - изображения товаров\n");
    
    while (1) {
        int client_socket;
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        
        client_socket = accept(server_socket, (struct sockaddr*)&client_addr, &client_len);
        if (client_socket < 0) {
            perror("Ошибка accept");
            continue;
        }
        
        char buffer[BUFFER_SIZE] = {0};
        ssize_t bytes_read = read(client_socket, buffer, BUFFER_SIZE - 1);
        
        if (bytes_read > 0) {
            HttpRequest req = parse_request(buffer);
            handle_request(client_socket, req, db);
            
            if (req.body) {
                free(req.body);
            }
        }
        
        close(client_socket);
    }
    
    close(server_socket);
    sqlite3_close(db);
    
    return 0;
}
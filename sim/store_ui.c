#include "store_ui.h"
#include "os_manifest.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef enum {
    ONESIM_LIST,
    ONESIM_LOADING,
    ONESIM_DETAIL,
    ONESIM_CONFIRM_INSTALL,
    ONESIM_CONFIRM_REMOVE,
    ONESIM_WORKING
} onesim_view_t;

typedef enum { ONESIM_REFRESH, ONESIM_INSTALL, ONESIM_REMOVE } onesim_job_t;

typedef struct {
    struct onesim_store_ui *ui;
    char id[OS_ID_SIZE];
    bool installed;
    bool in_repository;
} onesim_card_t;

struct onesim_store_ui {
    const os_pal_t *pal;
    os_lua_rt_t *runtime;
    void *mutex;
    lv_obj_t *root;
    lv_obj_t *status;
    onesim_view_t view;
    onesim_job_t job;
    bool busy;
    bool finished;
    os_err_t result;
    bool installed_only;
    size_t category;
    char selected[OS_ID_SIZE];
    bool selected_installed;
    bool selected_in_repository;
    os_app_detail_t detail;
    char message[256];
    onesim_card_t cards[OS_MAX_APPS];
    size_t card_count;
    os_state_t snapshot;
};

static const char *const category_names[] = {
    "", "tools", "game", "dashboard", "sensor", "automation",
    "social", "music", "education", "system", "driver", "demo"
};
static const char *const category_labels[] = {
    "全部", "工具", "游戏", "仪表盘", "传感器", "自动化",
    "社交", "音乐", "教育", "系统", "驱动", "演示"
};

static void onesim_render_list(onesim_store_ui_t *ui);
static void onesim_render_detail(onesim_store_ui_t *ui);
static void onesim_render_confirm(onesim_store_ui_t *ui, bool remove);
static void onesim_start_job(onesim_store_ui_t *ui, onesim_job_t job);

static lv_obj_t *onesim_label(lv_obj_t *parent, const char *text, int x, int y, int width)
{
    lv_obj_t *label = lv_label_create(parent);
    if (label == NULL) return NULL;
    lv_obj_set_pos(label, x, y);
    if (width > 0) {
        lv_obj_set_width(label, width);
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    }
    lv_label_set_text(label, text);
    return label;
}

static lv_obj_t *onesim_button(lv_obj_t *parent, const char *text,
                               int x, int y, int width, int height,
                               lv_event_cb_t callback, void *user)
{
    lv_obj_t *button = lv_btn_create(parent);
    lv_obj_t *label;
    if (button == NULL) return NULL;
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_pad_all(button, 2, 0);
    label = lv_label_create(button);
    if (label == NULL) return button;
    lv_label_set_text(label, text);
    lv_obj_center(label);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, user);
    return button;
}

static void onesim_screen(onesim_store_ui_t *ui, const char *title)
{
    lv_obj_clean(ui->root);
    onesim_label(ui->root, title, 7, 3, 300);
    ui->status = onesim_label(ui->root, ui->message, 5, 219, 310);
}

static bool onesim_is_installed(onesim_store_ui_t *ui, const char *id)
{
    char path[OS_PATH_SIZE];
    int n = snprintf(path, sizeof(path), "/store/apps/%s/app.lua", id);
    return n >= 0 && (size_t)n < sizeof(path) && ui->pal->fs_exists(path);
}

static void onesim_detail_callback(os_err_t result, const os_app_detail_t *detail, void *user)
{
    onesim_store_ui_t *ui = (onesim_store_ui_t *)user;
    if (ui->view != ONESIM_LOADING) return;
    if (result != OS_OK || detail == NULL || strcmp(detail->info.id, ui->selected)) {
        snprintf(ui->message, sizeof(ui->message), "详情加载失败: %s", os_error_string(result));
        if (ui->selected_installed) {
            ui->selected_in_repository = false;
            onesim_render_detail(ui);
        } else onesim_render_list(ui);
        return;
    }
    ui->detail = *detail;
    ui->message[0] = '\0';
    onesim_render_detail(ui);
}

static void onesim_open_card(lv_event_t *event)
{
    onesim_card_t *card = (onesim_card_t *)lv_event_get_user_data(event);
    onesim_store_ui_t *ui = card->ui;
    os_err_t result;
    snprintf(ui->selected, sizeof(ui->selected), "%s", card->id);
    ui->selected_installed = card->installed;
    ui->selected_in_repository = card->in_repository;
    if (!card->in_repository) {
        onesim_render_detail(ui);
        return;
    }
    ui->view = ONESIM_LOADING;
    onesim_screen(ui, "正在加载详情...");
    result = os_get_app_detail(ui->selected, onesim_detail_callback, ui);
    if (result != OS_OK) onesim_detail_callback(result, NULL, ui);
}

static void onesim_card(onesim_store_ui_t *ui, lv_obj_t *list, const char *id,
                        const os_app_info_t *info, bool installed)
{
    onesim_card_t *card;
    lv_obj_t *button, *label;
    char text[OS_SUMMARY_SIZE + 32];
    if (ui->card_count >= OS_MAX_APPS) return;
    card = &ui->cards[ui->card_count++];
    card->ui = ui;
    snprintf(card->id, sizeof(card->id), "%s", id);
    card->installed = installed;
    card->in_repository = info != NULL;
    button = lv_btn_create(list);
    if (button == NULL) return;
    lv_obj_set_size(button, 143, 59);
    lv_obj_set_style_pad_all(button, 5, 0);
    lv_obj_add_event_cb(button, onesim_open_card, LV_EVENT_CLICKED, card);
    label = lv_label_create(button);
    if (label != NULL) {
        lv_obj_set_size(label, 133, lv_font_get_line_height(
            lv_obj_get_style_text_font(label, LV_PART_MAIN)));
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        lv_label_set_text(label, info != NULL ? info->name : id);
    }
    snprintf(text, sizeof(text), "%s%s%s",
             info != NULL && info->publisher_verified ? "[V] " : "",
             installed ? "[已安装] " : "",
             info != NULL ? info->summary : "");
    label = onesim_label(button, text, 0, 22, 132);
    if (label != NULL) {
        lv_obj_set_height(label, lv_font_get_line_height(
            lv_obj_get_style_text_font(label, LV_PART_MAIN)));
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    }
}

typedef struct {
    onesim_store_ui_t *ui;
    lv_obj_t *list;
} onesim_installed_ctx_t;

static int onesim_installed_entry(const char *id, bool is_dir, void *user)
{
    onesim_installed_ctx_t *ctx = (onesim_installed_ctx_t *)user;
    size_t i;
    (void)is_dir;
    if (!onesim_is_installed(ctx->ui, id)) return OS_OK;
    for (i = 0; i < ctx->ui->card_count; i++)
        if (!strcmp(ctx->ui->cards[i].id, id)) return OS_OK;
    onesim_card(ctx->ui, ctx->list, id, NULL, true);
    return OS_OK;
}

static void onesim_category_clicked(lv_event_t *event)
{
    onesim_store_ui_t *ui = (onesim_store_ui_t *)lv_event_get_user_data(event);
    ui->installed_only = false;
    ui->category = (ui->category + 1) % (sizeof(category_names) / sizeof(category_names[0]));
    onesim_render_list(ui);
}

static void onesim_installed_clicked(lv_event_t *event)
{
    onesim_store_ui_t *ui = (onesim_store_ui_t *)lv_event_get_user_data(event);
    ui->installed_only = !ui->installed_only;
    onesim_render_list(ui);
}

static void onesim_refresh_clicked(lv_event_t *event)
{
    onesim_store_refresh((onesim_store_ui_t *)lv_event_get_user_data(event));
}

static void onesim_render_list(onesim_store_ui_t *ui)
{
    lv_obj_t *list;
    char text[48];
    size_t i;
    bool read_failed = false;
    onesim_installed_ctx_t installed;
    ui->view = ONESIM_LIST;
    onesim_screen(ui, "OneStore");
    snprintf(text, sizeof(text), "分类: %s", category_labels[ui->category]);
    onesim_button(ui->root, text, 4, 25, 117, 40, onesim_category_clicked, ui);
    onesim_button(ui->root, ui->installed_only ? "全部应用" : "已安装",
                  126, 25, 91, 40, onesim_installed_clicked, ui);
    onesim_button(ui->root, "刷新", 222, 25, 92, 40, onesim_refresh_clicked, ui);
    list = lv_obj_create(ui->root);
    if (list == NULL) return;
    lv_obj_set_pos(list, 3, 69);
    lv_obj_set_size(list, 314, 146);
    lv_obj_set_style_pad_all(list, 3, 0);
    lv_obj_set_style_pad_gap(list, 4, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_ROW_WRAP);
    ui->card_count = 0;
    if (os_get_state(&ui->snapshot) != OS_OK) {
        onesim_label(list, "无法读取商店状态", 0, 0, 280);
        return;
    }
    for (i = 0; i < ui->snapshot.app_count; i++) {
        os_app_info_t app;
        os_err_t result = os_get_app(i, &app);
        bool is_installed;
        if (result != OS_OK) {
            snprintf(ui->message, sizeof(ui->message), "读取应用失败: %s (%d)",
                     os_error_string(result), result);
            onesim_label(list, ui->message, 0, 0, 280);
            read_failed = true;
            break;
        }
        if (!ui->installed_only && ui->category != 0 &&
            strcmp(app.category, category_names[ui->category])) continue;
        is_installed = onesim_is_installed(ui, app.id);
        if (!ui->installed_only || is_installed)
            onesim_card(ui, list, app.id, &app, is_installed);
    }
    if (ui->installed_only && !read_failed) {
        installed.ui = ui;
        installed.list = list;
        if (os_get_installed_list(onesim_installed_entry, &installed) != OS_OK) {
            onesim_label(list, "无法读取已安装应用", 0, 0, 280);
            read_failed = true;
        }
    }
    if (ui->card_count == 0 && !read_failed) onesim_label(list, "没有应用", 0, 0, 280);
}

static void onesim_back(lv_event_t *event)
{
    onesim_store_ui_t *ui = (onesim_store_ui_t *)lv_event_get_user_data(event);
    ui->message[0] = '\0';
    onesim_render_list(ui);
}

static void onesim_run(lv_event_t *event)
{
    onesim_store_ui_t *ui = (onesim_store_ui_t *)lv_event_get_user_data(event);
    os_err_t result = os_launch(ui->selected);
    if (result != OS_OK) {
        snprintf(ui->message, sizeof(ui->message), "启动失败: %.200s",
                 os_rt_error(ui->runtime)[0] ? os_rt_error(ui->runtime) : os_error_string(result));
        onesim_render_detail(ui);
    } else {
        lv_obj_add_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
    }
}

static void onesim_install_prompt(lv_event_t *event)
{
    onesim_render_confirm((onesim_store_ui_t *)lv_event_get_user_data(event), false);
}

static void onesim_remove_prompt(lv_event_t *event)
{
    onesim_render_confirm((onesim_store_ui_t *)lv_event_get_user_data(event), true);
}

static void onesim_render_detail(onesim_store_ui_t *ui)
{
    lv_obj_t *body;
    char text[3072];
    ui->view = ONESIM_DETAIL;
    onesim_screen(ui, "应用详情");
    onesim_button(ui->root, "返回", 4, 25, 60, 40, onesim_back, ui);
    if (ui->selected_installed) {
        onesim_button(ui->root, "运行", 70, 25, 66, 40, onesim_run, ui);
        onesim_button(ui->root, "卸载", 142, 25, 66, 40, onesim_remove_prompt, ui);
    }
    if (ui->selected_in_repository)
        onesim_button(ui->root, ui->selected_installed ? "更新" : "安装",
                      214, 25, 100, 40, onesim_install_prompt, ui);
    body = lv_obj_create(ui->root);
    if (body == NULL) return;
    lv_obj_set_pos(body, 3, 69);
    lv_obj_set_size(body, 314, 146);
    lv_obj_set_style_pad_all(body, 5, 0);
    if (ui->selected_in_repository) {
        snprintf(text, sizeof(text), "%s  %s%s\n%s\n\n%s\n\n更新: %s",
                 ui->detail.info.name, ui->detail.info.version,
                 ui->detail.info.publisher_verified ? " [认证]" : "",
                 ui->detail.info.summary, ui->detail.description,
                 ui->detail.whats_new[0] ? ui->detail.whats_new : "-");
    } else {
        snprintf(text, sizeof(text), "%s\n离线应用：仓库详情不可用", ui->selected);
    }
    onesim_label(body, text, 0, 0, 290);
}

static void onesim_cancel_confirm(lv_event_t *event)
{
    onesim_render_detail((onesim_store_ui_t *)lv_event_get_user_data(event));
}

static void onesim_accept_confirm(lv_event_t *event)
{
    onesim_store_ui_t *ui = (onesim_store_ui_t *)lv_event_get_user_data(event);
    onesim_start_job(ui, ui->view == ONESIM_CONFIRM_REMOVE ? ONESIM_REMOVE : ONESIM_INSTALL);
}

static bool onesim_append(char *text, size_t size, size_t *used, const char *format, ...)
{
    int written;
    va_list args;
    va_start(args, format);
    written = vsnprintf(text + *used, size - *used, format, args);
    va_end(args);
    if (written < 0 || (size_t)written >= size - *used) return false;
    *used += (size_t)written;
    return true;
}

static void onesim_render_confirm(onesim_store_ui_t *ui, bool remove)
{
    char text[3072];
    size_t used = 0, i;
    bool complete = true;
    lv_obj_t *body;
    ui->view = remove ? ONESIM_CONFIRM_REMOVE : ONESIM_CONFIRM_INSTALL;
    onesim_screen(ui, remove ? "确认卸载" : "确认安装及权限");
    if (remove) {
        complete = onesim_append(text, sizeof(text), &used,
                                 "卸载 %s？应用数据也会被删除。", ui->selected);
    } else {
        complete = onesim_append(text, sizeof(text), &used,
                                 "%s %s\n发布者: %s%s\n权限:",
                                 ui->detail.info.name, ui->detail.info.version,
                                 ui->detail.info.publisher_id,
                                 ui->detail.info.publisher_verified ? " (已认证)" : "");
        if (ui->detail.permission_count == 0)
            complete = complete && onesim_append(text, sizeof(text), &used, " 无");
        for (i = 0; complete && i < ui->detail.permission_count; i++)
            complete = onesim_append(text, sizeof(text), &used, " %s", ui->detail.permissions[i]);
        complete = complete && onesim_append(text, sizeof(text), &used, "\n更新: %s",
                                             ui->detail.whats_new[0] ? ui->detail.whats_new : "-");
        if (complete && ui->detail.dep_count > 0) {
            complete = onesim_append(text, sizeof(text), &used, "\n组件:");
            for (i = 0; complete && i < ui->detail.dep_count; i++) {
                const os_dependency_t *dep = &ui->detail.deps[i];
                complete = onesim_append(text, sizeof(text), &used, "\n%s %s %s",
                                         dep->id, dep->version,
                                         dep->optional ? "(可选，不自动安装)" : "(必需)");
            }
        }
    }
    body = lv_obj_create(ui->root);
    if (body != NULL) {
        lv_obj_set_pos(body, 3, 43);
        lv_obj_set_size(body, 314, 127);
        lv_obj_set_style_pad_all(body, 5, 0);
        if (!complete || onesim_label(body, text, 0, 0, 290) == NULL) complete = false;
    } else complete = false;
    onesim_button(ui->root, "取消", 25, 175, 110, 40, onesim_cancel_confirm, ui);
    if (complete) onesim_button(ui->root, "确认", 180, 175, 110, 40, onesim_accept_confirm, ui);
    else onesim_label(ui->root, "无法显示完整确认信息", 4, 150, 300);
}

static bool onesim_confirm(const os_app_detail_t *detail, void *user)
{
    const onesim_store_ui_t *ui = (const onesim_store_ui_t *)user;
    return os_manifest_confirmation_matches(detail, &ui->detail);
}

static void onesim_worker(void *arg)
{
    onesim_store_ui_t *ui = (onesim_store_ui_t *)arg;
    os_err_t result;
    if (ui->job == ONESIM_REFRESH) result = os_refresh();
    else if (ui->job == ONESIM_INSTALL)
        result = os_install(ui->selected, onesim_confirm, NULL, ui);
    else result = os_uninstall(ui->selected);
    ui->pal->mutex_lock(ui->mutex);
    ui->result = result;
    ui->finished = true;
    ui->pal->mutex_unlock(ui->mutex);
}

static void onesim_start_job(onesim_store_ui_t *ui, onesim_job_t job)
{
    int result;
    if (ui->busy) return;
    ui->job = job;
    ui->busy = true;
    ui->finished = false;
    ui->view = ONESIM_WORKING;
    onesim_screen(ui, job == ONESIM_REFRESH ? "正在刷新..." :
                      job == ONESIM_INSTALL ? "正在安装..." : "正在卸载...");
    result = ui->pal->task_create(onesim_worker, "onesim-store", 8192, 2, ui);
    if (result != OS_OK) {
        ui->busy = false;
        snprintf(ui->message, sizeof(ui->message), "无法启动任务: %s",
                 os_error_string((os_err_t)result));
        onesim_render_list(ui);
    }
}

onesim_store_ui_t *onesim_store_create(const os_pal_t *pal, os_lua_rt_t *runtime)
{
    onesim_store_ui_t *ui;
    if (pal == NULL || runtime == NULL) return NULL;
    ui = (onesim_store_ui_t *)pal->mem_alloc(sizeof(*ui));
    if (ui == NULL) return NULL;
    memset(ui, 0, sizeof(*ui));
    ui->pal = pal;
    ui->runtime = runtime;
    ui->mutex = pal->mutex_create();
    ui->root = lv_obj_create(lv_scr_act());
    if (ui->mutex == NULL || ui->root == NULL) {
        if (ui->root != NULL) lv_obj_del(ui->root);
        if (ui->mutex != NULL) pal->mutex_destroy(ui->mutex);
        pal->mem_free(ui);
        return NULL;
    }
    lv_obj_set_size(ui->root, 320, 240);
    lv_obj_set_pos(ui->root, 0, 0);
    lv_obj_set_style_pad_all(ui->root, 0, 0);
    lv_obj_set_style_border_width(ui->root, 0, 0);
    lv_obj_clear_flag(ui->root, LV_OBJ_FLAG_SCROLLABLE);
    onesim_render_list(ui);
    return ui;
}

void onesim_store_destroy(onesim_store_ui_t *ui)
{
    bool finished;
    if (ui == NULL) return;
    do {
        ui->pal->mutex_lock(ui->mutex);
        finished = !ui->busy || ui->finished;
        ui->pal->mutex_unlock(ui->mutex);
        if (!finished) ui->pal->delay_ms(5);
    } while (!finished);
    lv_obj_del(ui->root);
    ui->pal->mutex_destroy(ui->mutex);
    ui->pal->mem_free(ui);
}

void onesim_store_show(onesim_store_ui_t *ui)
{
    if (ui == NULL) return;
    lv_obj_clear_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(ui->root);
    if (!ui->busy) onesim_render_list(ui);
}

void onesim_store_poll(onesim_store_ui_t *ui)
{
    bool finished;
    os_err_t result;
    if (ui == NULL || !ui->busy) return;
    ui->pal->mutex_lock(ui->mutex);
    finished = ui->finished;
    result = ui->result;
    ui->pal->mutex_unlock(ui->mutex);
    if (finished) {
        ui->busy = false;
        snprintf(ui->message, sizeof(ui->message), "%s: %s",
                 ui->job == ONESIM_REFRESH ? "刷新" : ui->job == ONESIM_INSTALL ? "安装" : "卸载",
                 os_error_string(result));
        onesim_render_list(ui);
    } else if (ui->job == ONESIM_INSTALL && ui->status != NULL) {
        os_state_t state;
        if (os_get_state(&state) == OS_OK) {
            char progress[80];
            if (state.download_total > 0)
                snprintf(progress, sizeof(progress), "下载: %lu / %lu",
                         (unsigned long)state.downloaded, (unsigned long)state.download_total);
            else snprintf(progress, sizeof(progress), "下载: %lu", (unsigned long)state.downloaded);
            lv_label_set_text(ui->status, progress);
        }
    }
}

void onesim_store_refresh(onesim_store_ui_t *ui)
{
    if (ui != NULL) onesim_start_job(ui, ONESIM_REFRESH);
}

void onesim_store_notice(onesim_store_ui_t *ui, const char *message)
{
    if (ui == NULL || message == NULL) return;
    snprintf(ui->message, sizeof(ui->message), "%s", message);
    if (ui->status != NULL) lv_label_set_text(ui->status, ui->message);
}

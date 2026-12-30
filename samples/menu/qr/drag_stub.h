/* No core selection in the standalone QR tests. */
unsigned menu_core_drag_ticket(void) { return 0; }
const menu_qr_transfer_t *menu_core_drag_acquire(unsigned ticket, bool *text)
{
   (void)ticket;
   (void)text;
   return NULL;
}
void menu_core_drag_release(const menu_qr_transfer_t *view) { (void)view; }
